/*
 * journal_flash.c - the journal's access to the flash or overwrite memory (JNL-1), and retiring (JNL-32). Everything
 * that only looks at the memory reads it in small chunks, to keep the stack small.
 */
#include <string.h>

#include "journal_internal.h"

#define CHUNK_SIZE 32U

/* How often a write that has to take is made before the memory counts as failing (JNL-33). */
#define SETTLE_ATTEMPTS 2U

/* The result of a flash call. The first that fails stops the journal. */
static cl_journal_status flash_result(cl_journal *journal, int result)
{
	if (result != 0) {
		journal->has_stopped = true;
		return CL_JOURNAL_FATAL;
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_flash_read(cl_journal *journal, uint32_t address, uint8_t *dst, uint32_t length)
{
	const cl_flash *flash = &journal->flash;

	if (journal->has_stopped) {
		return CL_JOURNAL_FATAL;
	}
	if (length == 0) {
		return CL_JOURNAL_OK;
	}
	return flash_result(journal, flash->read(flash->ctx, address, dst, length));
}

cl_journal_status cl_flash_program(cl_journal *journal, uint32_t address, const uint8_t *src, uint32_t length)
{
	const cl_flash *flash = &journal->flash;

	if (journal->has_stopped) {
		return CL_JOURNAL_FATAL;
	}
	return flash_result(journal, flash->program(flash->ctx, address, src, length));
}

cl_journal_status cl_flash_erase(cl_journal *journal, uint32_t sector)
{
	const cl_flash *flash = &journal->flash;

	if (journal->has_stopped || cl_is_overwrite(journal)) {
		return CL_JOURNAL_FATAL;
	}
	TRY(flash_result(journal, flash->erase(flash->ctx, sector)));

	if (sector < journal->base_count) {
		journal->is_erased[sector] = true;
		return CL_JOURNAL_OK;
	}

	uint32_t log_sector = sector - journal->base_count;

	journal->log[log_sector].is_valid = false;
	cl_log_release(journal, log_sector);
	return CL_JOURNAL_OK;
}

cl_journal_status cl_settle(cl_journal *journal, uint32_t address, const uint8_t *src, uint32_t length)
{
	for (uint32_t i = 0; i < SETTLE_ATTEMPTS; i++) {
		bool holds;

		TRY(cl_flash_program_checked(journal, address, src, length, &holds));
		if (holds) {
			return CL_JOURNAL_OK;
		}
	}
	return CL_JOURNAL_FATAL;
}

cl_journal_status cl_retire(cl_journal *journal, uint32_t sector)
{
	/* The chunk buffer is free here. It holds a page header, a confirmation or a log header, which are 32 bytes or
	 * one program unit at most. */
	const uint8_t *zeros = journal->chunk;

	memset(journal->chunk, 0, sizeof journal->chunk);
	if (sector >= journal->base_count) {
		uint32_t log_sector = sector - journal->base_count;

		journal->log[log_sector].is_valid = false;
		cl_log_release(journal, log_sector);
		return cl_settle(journal, cl_address(journal, sector, 0), zeros, journal->log_header_size);
	}

	uint32_t size = journal->confirmation_size;
	uint32_t end = cl_address(journal, sector + 1, 0);

	TRY(cl_settle(journal, end - 2 * size, zeros, size));
	TRY(cl_settle(journal, end - size, zeros, size));
	return cl_settle(journal, cl_address(journal, sector, 0), zeros, journal->page_header_size);
}

cl_journal_status cl_flash_holds(cl_journal *journal, uint32_t address, const uint8_t *bytes, uint32_t length,
				 bool *holds)
{
	uint8_t chunk[CHUNK_SIZE];

	*holds = false;

	for (uint32_t done = 0; done < length; done += CHUNK_SIZE) {
		uint32_t chunk_length = cl_min(length - done, CHUNK_SIZE);

		TRY(cl_flash_read(journal, address + done, chunk, chunk_length));
		if (memcmp(chunk, bytes + done, chunk_length) != 0) {
			return CL_JOURNAL_OK;
		}
	}

	*holds = true;
	return CL_JOURNAL_OK;
}

cl_journal_status cl_flash_program_checked(cl_journal *journal, uint32_t address, const uint8_t *src, uint32_t length,
					   bool *holds)
{
	*holds = false;
	TRY(cl_flash_program(journal, address, src, length));
	return cl_flash_holds(journal, address, src, length, holds);
}

cl_journal_status cl_flash_ranges_equal(cl_journal *journal, uint32_t first, uint32_t second, uint32_t length,
					bool *equal)
{
	uint8_t chunk[CHUNK_SIZE];

	*equal = true;

	for (uint32_t done = 0; done < length && *equal; done += CHUNK_SIZE) {
		uint32_t chunk_length = cl_min(length - done, CHUNK_SIZE);

		TRY(cl_flash_read(journal, first + done, chunk, chunk_length));
		TRY(cl_flash_holds(journal, second + done, chunk, chunk_length, equal));
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_flash_is_blank(cl_journal *journal, uint32_t address, bool *is_blank)
{
	uint8_t unit[CL_JOURNAL_MAX_UNIT];

	TRY(cl_flash_read(journal, address, unit, journal->flash.program_unit));

	*is_blank = true;
	for (uint32_t i = 0; i < journal->flash.program_unit; i++) {
		if (unit[i] != journal->flash.erase_value) {
			*is_blank = false;
		}
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_flash_crc(cl_journal *journal, uint32_t address, uint32_t length, uint32_t *crc)
{
	uint8_t chunk[CHUNK_SIZE];

	for (uint32_t done = 0; done < length; done += CHUNK_SIZE) {
		uint32_t chunk_length = cl_min(length - done, CHUNK_SIZE);

		TRY(cl_flash_read(journal, address + done, chunk, chunk_length));
		*crc = cl_crc32(*crc, chunk, chunk_length);
	}
	return CL_JOURNAL_OK;
}
