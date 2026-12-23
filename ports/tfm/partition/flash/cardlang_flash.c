/*
 * cardlang_flash.c - the CARDLANG_FLASH partition: read, program and erase within one flash region, for the
 * CARDLANG partition alone (cardlang_tfm.h).
 *
 * The region follows the platform's own areas in its flash_layout.h, unless the build names one with
 * CARDLANG_FLASH_OFFSET and CARDLANG_FLASH_SECTORS, as for the nRF54L15, whose non-secure image follows those areas.
 * The flash driver is the platform's FLASH_DEV_NAME, or the one its internal trusted storage uses.
 *
 * The region is flash, erase memory to the journal (ports/journal/README.md JNL-1). With CARDLANG_FLASH_OVERWRITE, it
 * acts as overwrite memory instead, written in lines of CARDLANG_FLASH_LINE bytes and never erased, as RRAM and MRAM
 * are. That needs a flash driver that writes over what is there, as AN521's on QEMU does, since its flash is RAM; it's
 * how the journal's overwrite mode is checked on TF-M. With CARDLANG_FLASH_NRF_RRAM, on Nordic's nRF54L, writes go
 * through rram_nrf.c, whole lines at a time, rather than the flash driver, which writes 4 bytes at a time.
 */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include "Driver_Flash.h"
#include "flash_layout.h"
#include "psa/service.h"
#include "psa_manifest/cardlang_flash.h"
#include "psa_manifest/pid.h"
#include "cardlang_tfm.h"
#ifdef CARDLANG_FLASH_NRF_RRAM
#include "rram_nrf.h"
#endif

#define SECTOR FLASH_AREA_IMAGE_SECTOR_SIZE
#ifndef FLASH_DEV_NAME
#define FLASH_DEV_NAME TFM_HAL_ITS_FLASH_DRIVER
#endif
#ifndef CARDLANG_FLASH_OFFSET
#define CARDLANG_FLASH_OFFSET (FLASH_OTP_NV_COUNTERS_AREA_OFFSET + FLASH_OTP_NV_COUNTERS_AREA_SIZE)
#endif
#ifndef CARDLANG_FLASH_SECTORS
#define CARDLANG_FLASH_SECTORS 32u
#endif
_Static_assert(CARDLANG_FLASH_OFFSET % SECTOR == 0, "the region starts on a sector");
_Static_assert(CARDLANG_FLASH_OFFSET + CARDLANG_FLASH_SECTORS * SECTOR <= FLASH_TOTAL_SIZE,
	       "the region is in the flash");

#define SIZE  (CARDLANG_FLASH_SECTORS * SECTOR)
#define CHUNK 256u

/* The kinds of memory, as cl_journal.h numbers them. */
#define ERASE_MEMORY     0u
#define OVERWRITE_MEMORY 1u
#ifdef CARDLANG_FLASH_OVERWRITE
#ifndef CARDLANG_FLASH_LINE
#define CARDLANG_FLASH_LINE 16u
#endif
#define MEMORY_KIND OVERWRITE_MEMORY
_Static_assert(SECTOR % CARDLANG_FLASH_LINE == 0, "a sector is whole lines");
#else
#define MEMORY_KIND ERASE_MEMORY
#endif
#if defined(CARDLANG_FLASH_NRF_RRAM) && (MEMORY_KIND != OVERWRITE_MEMORY || CARDLANG_FLASH_LINE != CL_RRAM_LINE)
#error "Nordic's RRAM is overwrite memory, in lines of CL_RRAM_LINE bytes"
#endif

/* A number in a request or an answer: 4 bytes, little-endian. */
#define NUMBER_SIZE 4u

/* The numbers of INFO's answer, and of READ's request. */
enum {
	INFO_SECTOR_SIZE,
	INFO_SECTOR_COUNT,
	INFO_PROGRAM_UNIT,
	INFO_MEMORY_KIND,
	INFO_NUMBERS
};
enum {
	READ_OFFSET,
	READ_LENGTH,
	READ_NUMBERS
};

/* The places of a 32-bit number's bytes, from the lowest. The byte at place i is shifted by i bytes. */
enum {
	SECOND = 1,
	THIRD = 2,
	FOURTH = 3
};

/* NOLINTNEXTLINE(readability-identifier-naming): the platform names its flash driver. */
extern ARM_DRIVER_FLASH FLASH_DEV_NAME;

/* A piece of a read or a program, in whole words, as the RRAM's writes want them. */
static union {
	uint8_t bytes[CHUNK];
	uint32_t words[CHUNK / sizeof(uint32_t)];
} chunk;

static uint32_t get_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[SECOND] << (SECOND * CHAR_BIT)) |
	       ((uint32_t)bytes[THIRD] << (THIRD * CHAR_BIT)) | ((uint32_t)bytes[FOURTH] << (FOURTH * CHAR_BIT));
}

static void put_le32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[SECOND] = (uint8_t)(value >> (SECOND * CHAR_BIT));
	bytes[THIRD] = (uint8_t)(value >> (THIRD * CHAR_BIT));
	bytes[FOURTH] = (uint8_t)(value >> (FOURTH * CHAR_BIT));
}

/* A range within the region, without overflow. */
static int in_region(uint32_t offset, uint32_t length)
{
	return offset <= SIZE && length <= SIZE - offset;
}

static psa_status_t info(const psa_msg_t *msg)
{
	uint8_t answer[INFO_NUMBERS * NUMBER_SIZE];
	if (msg->out_size[0] < sizeof answer) {
		return PSA_ERROR_BUFFER_TOO_SMALL;
	}
	put_le32(answer + INFO_SECTOR_SIZE * NUMBER_SIZE, SECTOR);
	put_le32(answer + INFO_SECTOR_COUNT * NUMBER_SIZE, CARDLANG_FLASH_SECTORS);
#ifdef CARDLANG_FLASH_OVERWRITE
	put_le32(answer + INFO_PROGRAM_UNIT * NUMBER_SIZE, CARDLANG_FLASH_LINE);
#else
	/* The driver's own unit. A platform's TFM_HAL_FLASH_PROGRAM_UNIT may be larger, for its own storage. */
	put_le32(answer + INFO_PROGRAM_UNIT * NUMBER_SIZE, FLASH_DEV_NAME.GetInfo()->program_unit);
#endif
	put_le32(answer + INFO_MEMORY_KIND * NUMBER_SIZE, MEMORY_KIND);
	psa_write(msg->handle, 0, answer, sizeof answer);
	return PSA_SUCCESS;
}

static psa_status_t read(const psa_msg_t *msg)
{
	uint8_t request[READ_NUMBERS * NUMBER_SIZE];
	uint32_t offset;
	uint32_t length;
	if (msg->in_size[0] != sizeof request || psa_read(msg->handle, 0, request, sizeof request) != sizeof request) {
		return PSA_ERROR_PROGRAMMER_ERROR;
	}
	offset = get_le32(request + READ_OFFSET * NUMBER_SIZE);
	length = get_le32(request + READ_LENGTH * NUMBER_SIZE);
	if (!in_region(offset, length) || msg->out_size[0] < length) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	for (uint32_t done = 0; done < length;) {
		uint32_t chunk_length = length - done < CHUNK ? length - done : CHUNK;
		if (FLASH_DEV_NAME.ReadData(CARDLANG_FLASH_OFFSET + offset + done, chunk.bytes, chunk_length) < 0) {
			return PSA_ERROR_STORAGE_FAILURE;
		}
		psa_write(msg->handle, 0, chunk.bytes, chunk_length);
		done += chunk_length;
	}
	return PSA_SUCCESS;
}

/* Writes the chunk's first length bytes at an address of the flash. Returns whether it did. */
static int write_chunk(uint32_t address, uint32_t length)
{
#ifdef CARDLANG_FLASH_NRF_RRAM
	cl_rram_write(address, chunk.words, length);
	return 1;
#else
	return FLASH_DEV_NAME.ProgramData(address, chunk.bytes, length) >= 0;
#endif
}

static psa_status_t program(const psa_msg_t *msg)
{
	uint8_t request[NUMBER_SIZE];
	uint32_t offset;
	uint32_t length = (uint32_t)msg->in_size[1];
	if (msg->in_size[0] != sizeof request || psa_read(msg->handle, 0, request, sizeof request) != sizeof request) {
		return PSA_ERROR_PROGRAMMER_ERROR;
	}
	offset = get_le32(request);
	if (!in_region(offset, length)) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
#ifdef CARDLANG_FLASH_OVERWRITE
	/* Overwrite memory is written in whole lines (ports/journal/README.md JNL-2). */
	if (offset % CARDLANG_FLASH_LINE != 0 || length % CARDLANG_FLASH_LINE != 0) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
#endif
	for (uint32_t done = 0; done < length;) {
		uint32_t chunk_length = length - done < CHUNK ? length - done : CHUNK;
		if (psa_read(msg->handle, 1, chunk.bytes, chunk_length) != chunk_length ||
		    !write_chunk(CARDLANG_FLASH_OFFSET + offset + done, chunk_length)) {
			return PSA_ERROR_STORAGE_FAILURE;
		}
		done += chunk_length;
	}
	return PSA_SUCCESS;
}

static psa_status_t erase(const psa_msg_t *msg)
{
	uint8_t request[NUMBER_SIZE];
	uint32_t sector;
	if (msg->in_size[0] != sizeof request || psa_read(msg->handle, 0, request, sizeof request) != sizeof request) {
		return PSA_ERROR_PROGRAMMER_ERROR;
	}
	sector = get_le32(request);
	if (sector >= CARDLANG_FLASH_SECTORS) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	if (MEMORY_KIND == OVERWRITE_MEMORY) {
		return PSA_ERROR_NOT_SUPPORTED;
	}
	return FLASH_DEV_NAME.EraseSector(CARDLANG_FLASH_OFFSET + sector * SECTOR) < 0 ? PSA_ERROR_STORAGE_FAILURE
										       : PSA_SUCCESS;
}

static psa_status_t serve(const psa_msg_t *msg)
{
	/* The region is the CARDLANG partition's alone. */
	if (msg->client_id != TFM_SP_CARDLANG) {
		return PSA_ERROR_NOT_PERMITTED;
	}
	switch (msg->type) {
	case CARDLANG_FLASH_INFO:
		return info(msg);
	case CARDLANG_FLASH_READ:
		return read(msg);
	case CARDLANG_FLASH_PROGRAM:
		return program(msg);
	case CARDLANG_FLASH_ERASE:
		return erase(msg);
	default:
		return PSA_ERROR_NOT_SUPPORTED;
	}
}

void cardlang_flash_main(void)
{
	psa_msg_t msg;

	(void)FLASH_DEV_NAME.Initialize(NULL);
#ifdef CARDLANG_FLASH_NRF_RRAM
	cl_rram_init();
#endif
	for (;;) {
		psa_signal_t signals = psa_wait(PSA_WAIT_ANY, PSA_BLOCK);
		if ((signals & CARDLANG_FLASH_SERVICE_SIGNAL) != 0 &&
		    psa_get(CARDLANG_FLASH_SERVICE_SIGNAL, &msg) == PSA_SUCCESS) {
			psa_reply(msg.handle, serve(&msg));
		}
	}
}
