/*
 * journal_view.c - what is in the region, without the data (journal_view.h). It reads the log with the functions that
 * recovery uses.
 */
#include "journal_view.h"

#include <string.h>

#include "journal_internal.h"

void cl_journal_view_get_region(const cl_journal *journal, cl_journal_view_region *region)
{
	region->memory_kind = journal->flash.kind;
	region->sector_size = journal->flash.sector_size;
	region->program_unit = journal->flash.program_unit;
	region->base_sector_count = journal->base_count;
	region->log_sector_count = journal->layout.log_sectors;
	region->next_tag = journal->next_tag;
}

void cl_journal_view_get_base_sector(const cl_journal *journal, uint32_t sector, cl_journal_view_base_sector *state)
{
	memset(state, 0, sizeof *state);
	state->is_spare = true;
	for (uint32_t i = 0; i < journal->page_count; i++) {
		if (journal->pages[i].sector == sector) {
			state->is_spare = false;
			state->page = i;
			state->version = journal->pages[i].version;
			state->applied = journal->pages[i].applied;
		}
	}
}

void cl_journal_view_get_log_sector(const cl_journal *journal, uint32_t log_sector, cl_journal_view_log_sector *state)
{
	bool is_in_use = (cl_log_sectors_in_use(journal) & cl_log_bit(log_sector)) != 0;

	state->state = is_in_use ? CL_JOURNAL_VIEW_IN_USE : CL_JOURNAL_VIEW_FREE;
	if (journal->current == log_sector) {
		state->state = CL_JOURNAL_VIEW_CURRENT;
	}
	state->number = journal->log[log_sector].is_valid ? journal->log[log_sector].number : 0;
}

/* The type of a valid record. */
static cl_journal_view_type type_of(const cl_record *record)
{
	switch (record->type) {
	case CL_RECORD_SEGMENT:
		return record->is_commit ? CL_JOURNAL_VIEW_COMMITTED_SEGMENT : CL_JOURNAL_VIEW_SEGMENT;
	case CL_RECORD_COMMIT:
		return CL_JOURNAL_VIEW_COMMIT;
	case CL_RECORD_CANCEL:
		return CL_JOURNAL_VIEW_CANCEL;
	case CL_RECORD_RETRY:
		return CL_JOURNAL_VIEW_RETRY;
	case CL_RECORD_SEAL:
		return CL_JOURNAL_VIEW_SEAL;
	case CL_RECORD_STOP:
		return CL_JOURNAL_VIEW_STOP;
	default:
		return CL_JOURNAL_VIEW_BROKEN;
	}
}

static void describe(const cl_record *record, cl_journal_view_record *view)
{
	view->type = type_of(record);
	view->size = record->size;
	view->tag = record->tag;
	view->partition = record->partition;
	view->offset = record->offset;
	view->length = record->length;
	if (record->type == CL_RECORD_COMMIT) {
		view->number = record->segment_count;
	} else if (record->type == CL_RECORD_CANCEL) {
		view->number = record->update;
	} else if (record->type == CL_RECORD_RETRY) {
		view->number = record->original_number;
		view->offset = record->original_position;
	}
}

/* What is at a place where there is no valid record. */
static cl_journal_status describe_end(cl_journal *journal, cl_log_place place, cl_journal_view_record *view)
{
	bool is_blank = true;

	if (!cl_is_overwrite(journal) && place.position + journal->flash.program_unit <= journal->flash.sector_size) {
		TRY(cl_flash_is_blank(journal, cl_log_address(journal, place), &is_blank));
	}
	view->type = is_blank ? CL_JOURNAL_VIEW_END : CL_JOURNAL_VIEW_BROKEN;
	return CL_JOURNAL_OK;
}

/* Whether a sector's log ends with this record. */
static bool is_last(const cl_journal_view_record *view)
{
	return view->type == CL_JOURNAL_VIEW_STOP || view->type == CL_JOURNAL_VIEW_BROKEN ||
	       (view->type == CL_JOURNAL_VIEW_END && view->position > 0);
}

cl_journal_status cl_journal_view_next_record(cl_journal *journal, uint32_t log_sector, cl_journal_view_record *record)
{
	bool is_over = is_last(record) || !journal->log[log_sector].is_valid;
	cl_log_place place = {log_sector,
			      record->position > 0 ? record->position + record->size : journal->log_header_size};
	cl_record found;

	memset(record, 0, sizeof *record);
	record->position = place.position;
	if (is_over) {
		return CL_JOURNAL_OK;
	}

	TRY(cl_read_record(journal, place, &found));
	if (found.size == 0) {
		return describe_end(journal, place, record);
	}
	describe(&found, record);
	return CL_JOURNAL_OK;
}
