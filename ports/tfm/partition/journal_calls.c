/*
 * journal_calls.c - the calls of a demo build (journal_calls.h). An answer is built from the fields of the journal's
 * view, one by one, and never from the flash's bytes, so that no stored data can leave with it.
 */
#include "journal_calls.h"

#include "cardlang_tfm.h"
#include "journal_view.h"
#include "tfm_internal.h"

/* A number in a request or an answer. */
#define WORD_SIZE 4u

/* The request for a log sector's records. */
enum {
	RECORDS_LOG_SECTOR = 0,
	RECORDS_FIRST,
	RECORDS_WORDS
};

/* Adds words to the answer. The caller has checked that they fit. */
static void answer_words(const psa_msg_t *msg, const uint32_t *words, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++) {
		uint8_t bytes[WORD_SIZE];

		cl_tfm_put_le32(bytes, words[i]);
		psa_write(msg->handle, 0, bytes, sizeof bytes);
	}
}

static psa_status_t show_region(const cl_journal *journal, const psa_msg_t *msg)
{
	cl_journal_view_region region;

	cl_journal_view_get_region(journal, &region);
	if (msg->out_size[0] / WORD_SIZE < CARDLANG_TFM_REGION_WORDS +
						   region.base_sector_count * CARDLANG_TFM_BASE_WORDS +
						   region.log_sector_count * CARDLANG_TFM_LOG_WORDS) {
		return PSA_ERROR_BUFFER_TOO_SMALL;
	}

	const uint32_t region_words[CARDLANG_TFM_REGION_WORDS] = {
		[CARDLANG_TFM_REGION_MEMORY_KIND] = region.memory_kind,
		[CARDLANG_TFM_REGION_SECTOR_SIZE] = region.sector_size,
		[CARDLANG_TFM_REGION_PROGRAM_UNIT] = region.program_unit,
		[CARDLANG_TFM_REGION_BASE_SECTORS] = region.base_sector_count,
		[CARDLANG_TFM_REGION_LOG_SECTORS] = region.log_sector_count,
		[CARDLANG_TFM_REGION_NEXT_TAG] = region.next_tag,
	};
	answer_words(msg, region_words, CARDLANG_TFM_REGION_WORDS);

	for (uint32_t i = 0; i < region.base_sector_count; i++) {
		cl_journal_view_base_sector sector;

		cl_journal_view_get_base_sector(journal, i, &sector);
		const uint32_t words[CARDLANG_TFM_BASE_WORDS] = {
			[CARDLANG_TFM_BASE_HAS_PAGE] = sector.is_spare ? 0 : 1,
			[CARDLANG_TFM_BASE_PAGE] = sector.page,
			[CARDLANG_TFM_BASE_VERSION] = sector.version,
			[CARDLANG_TFM_BASE_APPLIED] = sector.applied,
		};
		answer_words(msg, words, CARDLANG_TFM_BASE_WORDS);
	}
	for (uint32_t i = 0; i < region.log_sector_count; i++) {
		cl_journal_view_log_sector sector;

		cl_journal_view_get_log_sector(journal, i, &sector);
		const uint32_t words[CARDLANG_TFM_LOG_WORDS] = {
			[CARDLANG_TFM_LOG_STATE] = (uint32_t)sector.state,
			[CARDLANG_TFM_LOG_NUMBER] = sector.number,
		};
		answer_words(msg, words, CARDLANG_TFM_LOG_WORDS);
	}
	return PSA_SUCCESS;
}

static void answer_record(const psa_msg_t *msg, const cl_journal_view_record *record)
{
	const uint32_t words[CARDLANG_TFM_RECORD_WORDS] = {
		[CARDLANG_TFM_RECORD_TYPE] = (uint32_t)record->type, [CARDLANG_TFM_RECORD_POSITION] = record->position,
		[CARDLANG_TFM_RECORD_SIZE] = record->size,           [CARDLANG_TFM_RECORD_TAG] = record->tag,
		[CARDLANG_TFM_RECORD_PARTITION] = record->partition, [CARDLANG_TFM_RECORD_OFFSET] = record->offset,
		[CARDLANG_TFM_RECORD_LENGTH] = record->length,       [CARDLANG_TFM_RECORD_NUMBER] = record->number,
	};
	answer_words(msg, words, CARDLANG_TFM_RECORD_WORDS);
}

/* How far a log sector was read: how many of its records, and the last of them. */
typedef struct {
	uint32_t log_sector;
	/* The log sector's number, which is new each time the sector is used again. 0 if nothing was read. */
	uint32_t number;
	uint32_t count;
	cl_journal_view_record record;
} reading;

/* Where to begin, to reach the first-th record of a log sector: where the last call ended, if that was in this sector
 * and not behind the record, or else at the sector's start. Records that are written never change. */
static reading begin_reading(const cl_journal *journal, const reading *last, uint32_t log_sector, uint32_t first)
{
	cl_journal_view_log_sector sector;
	reading beginning = {0};

	cl_journal_view_get_log_sector(journal, log_sector, &sector);
	if (sector.number != 0 && last->log_sector == log_sector && last->number == sector.number &&
	    last->count <= first) {
		return *last;
	}
	beginning.log_sector = log_sector;
	beginning.number = sector.number;
	return beginning;
}

/* The records of a log sector from the first-th on, as many as fit. A caller can't name a place in the sector, so it
 * can't have the bytes in the middle of a record read as one. */
static psa_status_t show_records(cl_tfm_store *store, const psa_msg_t *msg, uint32_t log_sector, uint32_t first)
{
	static reading last;
	uint32_t room = (uint32_t)(msg->out_size[0] / (CARDLANG_TFM_RECORD_WORDS * WORD_SIZE));

	if (log_sector >= store->layout.log_sectors) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	last = begin_reading(&store->journal, &last, log_sector, first);
	while (room > 0) {
		cl_journal_view_record record = last.record;
		cl_journal_status status = cl_journal_view_next_record(&store->journal, log_sector, &record);

		if (cl_tfm_journal_status(store, status) != CL_OK) {
			return PSA_ERROR_STORAGE_FAILURE;
		}
		if (record.type == CL_JOURNAL_VIEW_END) {
			break;
		}
		if (last.count >= first) {
			answer_record(msg, &record);
			room--;
		}
		last.record = record;
		last.count++;
	}
	return PSA_SUCCESS;
}

/* Whether the journal is open. It isn't if the storage couldn't be used at the start. */
static bool is_open(const cl_tfm_store *store)
{
	return store->application_count > 0 && store->generation > 0 && !store->is_down;
}

psa_status_t cl_tfm_show_journal(cl_tfm_store *store, const psa_msg_t *msg)
{
	uint8_t request[RECORDS_WORDS * WORD_SIZE];

	if (!is_open(store)) {
		return PSA_ERROR_BAD_STATE;
	}
	if (msg->in_size[0] == 0) {
		return show_region(&store->journal, msg);
	}
	if (msg->in_size[0] != sizeof request || psa_read(msg->handle, 0, request, sizeof request) != sizeof request) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	return show_records(store, msg, cl_tfm_get_le32(request + RECORDS_LOG_SECTOR * WORD_SIZE),
			    cl_tfm_get_le32(request + RECORDS_FIRST * WORD_SIZE));
}

psa_status_t cl_tfm_cut_commit(cl_tfm_store *store, const psa_msg_t *msg)
{
	uint8_t request[WORD_SIZE];

	if (!is_open(store)) {
		return PSA_ERROR_BAD_STATE;
	}
	if (msg->in_size[0] != sizeof request || psa_read(msg->handle, 0, request, sizeof request) != sizeof request) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	store->cut_at_commit = cl_tfm_get_le32(request);
	return PSA_SUCCESS;
}
