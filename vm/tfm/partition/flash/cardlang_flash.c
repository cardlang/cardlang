/*
 * cardlang_flash.c - the CARDLANG_FLASH partition: read, program and erase within one flash region, for the
 * CARDLANG partition alone (cardlang_tfm.h).
 *
 * The region follows the platform's own areas in its flash_layout.h, unless the build names one with
 * CARDLANG_FLASH_OFFSET and CARDLANG_FLASH_SECTORS.
 */
#include <stddef.h>
#include <stdint.h>

#include "Driver_Flash.h"
#include "flash_layout.h"
#include "psa/service.h"
#include "psa_manifest/cardlang_flash.h"
#include "psa_manifest/pid.h"
#include "cardlang_tfm.h"

#define SECTOR FLASH_AREA_IMAGE_SECTOR_SIZE
#ifndef CARDLANG_FLASH_OFFSET
#define CARDLANG_FLASH_OFFSET (FLASH_OTP_NV_COUNTERS_AREA_OFFSET + FLASH_OTP_NV_COUNTERS_AREA_SIZE)
#endif
#ifndef CARDLANG_FLASH_SECTORS
#define CARDLANG_FLASH_SECTORS 32u
#endif
_Static_assert(CARDLANG_FLASH_OFFSET % SECTOR == 0, "the region starts on a sector");
_Static_assert(CARDLANG_FLASH_OFFSET + CARDLANG_FLASH_SECTORS * SECTOR <= FLASH_TOTAL_SIZE, "the region is in the flash");

#define SIZE (CARDLANG_FLASH_SECTORS * SECTOR)
#define CHUNK 256u

extern ARM_DRIVER_FLASH FLASH_DEV_NAME;

static uint8_t buf[CHUNK];

static uint32_t get32(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static void put32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}

/* A range within the region, without overflow. */
static int in_region(uint32_t off, uint32_t n)
{
    return off <= SIZE && n <= SIZE - off;
}

static psa_status_t info(const psa_msg_t *msg)
{
    uint8_t out[12];
    if (msg->out_size[0] < sizeof out) {
        return PSA_ERROR_BUFFER_TOO_SMALL;
    }
    put32(out, SECTOR);
    put32(out + 4, CARDLANG_FLASH_SECTORS);
    put32(out + 8, TFM_HAL_FLASH_PROGRAM_UNIT);
    psa_write(msg->handle, 0, out, sizeof out);
    return PSA_SUCCESS;
}

static psa_status_t read(const psa_msg_t *msg)
{
    uint8_t req[8];
    uint32_t off, n;
    if (msg->in_size[0] != sizeof req || psa_read(msg->handle, 0, req, sizeof req) != sizeof req) {
        return PSA_ERROR_PROGRAMMER_ERROR;
    }
    off = get32(req); n = get32(req + 4);
    if (!in_region(off, n) || msg->out_size[0] < n) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    for (uint32_t done = 0; done < n; ) {
        uint32_t k = n - done < CHUNK ? n - done : CHUNK;
        if (FLASH_DEV_NAME.ReadData(CARDLANG_FLASH_OFFSET + off + done, buf, k) < 0) {
            return PSA_ERROR_STORAGE_FAILURE;
        }
        psa_write(msg->handle, 0, buf, k);
        done += k;
    }
    return PSA_SUCCESS;
}

static psa_status_t program(const psa_msg_t *msg)
{
    uint8_t req[4];
    uint32_t off, n = (uint32_t)msg->in_size[1];
    if (msg->in_size[0] != sizeof req || psa_read(msg->handle, 0, req, sizeof req) != sizeof req) {
        return PSA_ERROR_PROGRAMMER_ERROR;
    }
    off = get32(req);
    if (!in_region(off, n)) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    for (uint32_t done = 0; done < n; ) {
        uint32_t k = n - done < CHUNK ? n - done : CHUNK;
        if (psa_read(msg->handle, 1, buf, k) != k
            || FLASH_DEV_NAME.ProgramData(CARDLANG_FLASH_OFFSET + off + done, buf, k) < 0) {
            return PSA_ERROR_STORAGE_FAILURE;
        }
        done += k;
    }
    return PSA_SUCCESS;
}

static psa_status_t erase(const psa_msg_t *msg)
{
    uint8_t req[4];
    uint32_t sector;
    if (msg->in_size[0] != sizeof req || psa_read(msg->handle, 0, req, sizeof req) != sizeof req) {
        return PSA_ERROR_PROGRAMMER_ERROR;
    }
    sector = get32(req);
    if (sector >= CARDLANG_FLASH_SECTORS) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    return FLASH_DEV_NAME.EraseSector(CARDLANG_FLASH_OFFSET + sector * SECTOR) < 0 ? PSA_ERROR_STORAGE_FAILURE
                                                                                 : PSA_SUCCESS;
}

static psa_status_t serve(const psa_msg_t *msg)
{
    if (msg->client_id != TFM_SP_CARDLANG) {          /* the region is the CARDLANG partition's alone */
        return PSA_ERROR_NOT_PERMITTED;
    }
    switch (msg->type) {
    case CARDLANG_FLASH_INFO: return info(msg);
    case CARDLANG_FLASH_READ: return read(msg);
    case CARDLANG_FLASH_PROGRAM: return program(msg);
    case CARDLANG_FLASH_ERASE: return erase(msg);
    default: return PSA_ERROR_NOT_SUPPORTED;
    }
}

void cardlang_flash_main(void)
{
    psa_msg_t msg;

    (void)FLASH_DEV_NAME.Initialize(NULL);
    for (;;) {
        psa_signal_t signals = psa_wait(PSA_WAIT_ANY, PSA_BLOCK);
        if (signals & CARDLANG_FLASH_SERVICE_SIGNAL) {
            if (psa_get(CARDLANG_FLASH_SERVICE_SIGNAL, &msg) == PSA_SUCCESS) {
                psa_reply(msg.handle, serve(&msg));
            }
        }
    }
}
