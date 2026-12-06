/*
 * journal_log.c - the log: which of its sectors are free (JNL-8), and appending records (JNL-10).
 */
#include "journal_internal.h"

/* How often cl_log_open_sector goes round the log: the second time tries sectors again whose header failed. */
#define ROUNDS 2U

void cl_log_add_tag(cl_journal *journal, uint32_t log_sector, uint32_t tag)
{
	cl_journal_log_sector *sector = &journal->log[log_sector];

	sector->lowest_tag = cl_min(sector->lowest_tag, tag);
	sector->highest_tag = cl_max(sector->highest_tag, tag);
}

void cl_log_release(cl_journal *journal, uint32_t log_sector)
{
	journal->log[log_sector].lowest_tag = UINT32_MAX;
	journal->log[log_sector].highest_tag = 0;
}

/* The set of log sectors that may have records of a tag. */
static uint32_t sectors_with_tag(const cl_journal *journal, uint32_t tag)
{
	uint32_t sectors = 0;

	for (uint32_t i = 0; i < journal->layout.log_sectors; i++) {
		if (tag >= journal->log[i].lowest_tag && tag <= journal->log[i].highest_tag) {
			sectors |= cl_log_bit(i);
		}
	}
	return sectors;
}

/* The set of log sectors that have live records: of what is open, or of commits that aren't in every page yet. */
static uint32_t sectors_in_use(const cl_journal *journal)
{
	uint32_t sectors = 0;

	if (journal->in_transaction || journal->in_update) {
		sectors |= sectors_with_tag(journal, journal->transaction.tag);
	}
	for (uint32_t i = 0; i < journal->index_count; i++) {
		const cl_journal_entry *entry = &journal->index[i];

		if (entry->state != CL_ENTRY_COMMITTED || !cl_index_is_applied(journal, entry)) {
			sectors |= sectors_with_tag(journal, entry->tag);
		}
	}
	return sectors;
}

uint32_t cl_log_count_free(const cl_journal *journal)
{
	uint32_t used = sectors_in_use(journal);
	uint32_t count = 0;

	if (journal->current != CL_NO_SECTOR) {
		used |= cl_log_bit(journal->current);
	}
	for (uint32_t i = 0; i < journal->layout.log_sectors; i++) {
		if ((used & cl_log_bit(i)) == 0) {
			count++;
		}
	}
	return count;
}

/* Erases a free log sector, on erase memory, and gives it a header. On overwrite memory the header is written over the
 * old one. If the header doesn't read back, its number is used up all the same. */
static cl_journal_status start_sector(cl_journal *journal, uint32_t log_sector, bool *is_open)
{
	uint8_t header[CL_PADDED(CL_LOG_HEADER_BYTES)];
	cl_log_place start = {log_sector, 0};

	if (cl_is_overwrite(journal)) {
		journal->log[log_sector].is_valid = false;
		cl_log_release(journal, log_sector);
	} else {
		TRY(cl_flash_erase(journal, journal->base_count + log_sector));
	}

	uint32_t number = journal->next_log_number++;
	uint32_t size = cl_encode_log_header(journal, number, header);

	TRY(cl_flash_program_checked(journal, cl_log_address(journal, start), header, size, is_open));
	if (*is_open) {
		journal->log[log_sector].number = number;
		journal->log[log_sector].header_crc = cl_log_header_crc(header);
		journal->log[log_sector].is_valid = true;
		journal->current = log_sector;
		journal->last_opened = log_sector;
		journal->position = size;
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_log_open_sector(cl_journal *journal, bool *is_open)
{
	uint32_t count = journal->layout.log_sectors;
	uint32_t previous = journal->current;
	uint32_t start = previous != CL_NO_SECTOR ? previous : journal->last_opened;
	uint32_t used = sectors_in_use(journal);

	if (previous != CL_NO_SECTOR) {
		used |= cl_log_bit(previous);
	}
	journal->current = CL_NO_SECTOR;
	*is_open = false;

	for (uint32_t i = 1; i <= ROUNDS * count && !*is_open; i++) {
		uint32_t next = (start + i) % count;

		if ((used & cl_log_bit(next)) == 0) {
			TRY(start_sector(journal, next, is_open));
		}
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_log_write(cl_journal *journal, const cl_encoded *record, uint32_t space_after,
			       cl_write_result *result, cl_log_place *place)
{
	bool is_open = journal->current != CL_NO_SECTOR &&
		       journal->position + record->size + space_after <= journal->flash.sector_size;

	if (!is_open) {
		TRY(cl_log_open_sector(journal, &is_open));
	}
	if (!is_open) {
		*result = CL_WRITE_NO_SECTOR;
		return CL_JOURNAL_OK;
	}

	bool holds;

	place->log_sector = journal->current;
	place->position = journal->position;
	journal->position += record->size;
	cl_log_add_tag(journal, place->log_sector, record->tag);

	uint32_t header_crc = journal->log[place->log_sector].header_crc;

	cl_tie(record->bytes, header_crc);
	cl_journal_status status =
		cl_flash_program_checked(journal, cl_log_address(journal, *place), record->bytes, record->size, &holds);
	cl_tie(record->bytes, header_crc);
	TRY(status);
	*result = holds ? CL_WRITE_OK : CL_WRITE_UNREADABLE;
	if (!holds) {
		journal->current = CL_NO_SECTOR;
	}
	return CL_JOURNAL_OK;
}

/* Writes a record again that didn't read back at a place, behind a retry record that names the place. */
static cl_journal_status write_again(cl_journal *journal, const cl_encoded *record, cl_write_result *result,
				     cl_log_place *place)
{
	uint8_t bytes[CL_PADDED(CL_SMALL_RECORD_BYTES)];
	uint32_t number = journal->log[place->log_sector].number;
	cl_encoded retry = {bytes, cl_encode_retry(journal, number, place->position, bytes), record->tag};
	cl_log_place retry_place;

	TRY(cl_log_write(journal, &retry, record->size, result, &retry_place));
	return *result == CL_WRITE_OK ? cl_log_write(journal, record, 0, result, place) : CL_JOURNAL_OK;
}

cl_journal_status cl_log_append(cl_journal *journal, const cl_encoded *record, bool *is_written, cl_log_place *place)
{
	cl_write_result result;

	TRY(cl_log_write(journal, record, 0, &result, place));
	if (result == CL_WRITE_UNREADABLE) {
		TRY(write_again(journal, record, &result, place));
	}
	*is_written = result == CL_WRITE_OK;
	return CL_JOURNAL_OK;
}
