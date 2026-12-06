/*
 * journal_replay.c - reading the log at a start, in one pass (JNL-22 step 4).
 *
 * It rebuilds the index as it was before the restart. The segments of a transaction are in the index too, as open
 * entries, until its commit is read. There is room for them, because there was when they were written. If the next
 * record is of another commit, the transaction never committed, and its entries are removed.
 */
#include <string.h>

#include "journal_internal.h"

/* What a retry record says about the record behind it, which is a copy: where the original is. */
typedef struct {
	bool is_copy;
	uint32_t number;
	uint32_t position;
	/* The original can still be read, and is the same as the copy. */
	bool is_readable;
	/* Where it is, if it's readable. */
	cl_log_place place;
} original;

typedef struct {
	/* The transaction whose segments are gathered, or CL_NO_TAG. */
	uint32_t open_tag;
	uint32_t highest_tag;
	/* From the retry record that was just read, if it was one. */
	original next;
	cl_last_commit *last;
} replay;

/* Of the log sectors that aren't in the set done, the one with the lowest number, or CL_NO_SECTOR. */
static uint32_t next_in_order(const cl_journal *journal, uint32_t done)
{
	uint32_t next = CL_NO_SECTOR;

	for (uint32_t i = 0; i < journal->layout.log_sectors; i++) {
		bool is_left = journal->log[i].is_valid && (done & cl_log_bit(i)) == 0;

		if (is_left && (next == CL_NO_SECTOR || journal->log[i].number < journal->log[next].number)) {
			next = i;
		}
	}
	return next;
}

static uint32_t find_number(const cl_journal *journal, uint32_t number)
{
	for (uint32_t i = 0; i < journal->layout.log_sectors; i++) {
		if (journal->log[i].is_valid && journal->log[i].number == number) {
			return i;
		}
	}
	return CL_NO_SECTOR;
}

/* Whether the records at two places are the same record: equal but for their CRC fields, which are tied to their
 * sectors (JNL-9). */
static cl_journal_status is_same_record(cl_journal *journal, cl_log_place first, cl_log_place second, uint32_t size,
					bool *is_same)
{
	uint8_t first_head[CL_SEGMENT_HEADER];
	uint8_t second_head[CL_SEGMENT_HEADER];
	uint32_t head = cl_min(size, CL_SEGMENT_HEADER);

	TRY(cl_flash_read(journal, cl_log_address(journal, first), first_head, head));
	TRY(cl_flash_read(journal, cl_log_address(journal, second), second_head, head));
	cl_tie(first_head, journal->log[first.log_sector].header_crc);
	cl_tie(second_head, journal->log[second.log_sector].header_crc);

	*is_same = memcmp(first_head, second_head, head) == 0;
	if (*is_same && size > head) {
		TRY(cl_flash_ranges_equal(journal, cl_log_address(journal, first) + head,
					  cl_log_address(journal, second) + head, size - head, is_same));
	}
	return CL_JOURNAL_OK;
}

/* Finds out whether the original of a copy can still be read. Then it's as live as the copy (JNL-8). */
static cl_journal_status check_original(cl_journal *journal, cl_log_place copy, const cl_record *record,
					original *source)
{
	if (!source->is_copy) {
		return CL_JOURNAL_OK;
	}

	source->place.log_sector = find_number(journal, source->number);
	source->place.position = source->position;
	if (source->place.log_sector == CL_NO_SECTOR) {
		return CL_JOURNAL_OK;
	}

	TRY(is_same_record(journal, source->place, copy, record->size, &source->is_readable));
	if (source->is_readable) {
		cl_log_add_tag(journal, source->place.log_sector, record->tag);
	}
	return CL_JOURNAL_OK;
}

/* A copy takes the place of its original, if that's one of the open transaction's segments. */
static bool replace_segment(cl_journal *journal, cl_log_place copy, const cl_record *record, const original *source)
{
	if (!source->is_readable) {
		return false;
	}

	uint32_t address = cl_log_address(journal, source->place) + CL_SEGMENT_HEADER;

	for (uint32_t i = 0; i < journal->index_count; i++) {
		cl_journal_entry *entry = &journal->index[i];

		if (entry->state == CL_ENTRY_OPEN && entry->tag == record->tag && entry->address == address) {
			entry->address = cl_log_address(journal, copy) + CL_SEGMENT_HEADER;
			return true;
		}
	}
	return false;
}

static cl_journal_status add_entry(cl_journal *journal, const cl_record *segment, cl_log_place place)
{
	if (journal->index_count == CL_JOURNAL_MAX_INDEX) {
		return CL_JOURNAL_FATAL;
	}
	cl_index_add(journal, segment, place, CL_ENTRY_OPEN);
	return CL_JOURNAL_OK;
}

static cl_journal_status gather_segment(cl_journal *journal, replay *state, cl_log_place place, const cl_record *record,
					const original *source)
{
	if (replace_segment(journal, place, record, source)) {
		return CL_JOURNAL_OK;
	}
	state->open_tag = record->tag;
	return add_entry(journal, record, place);
}

/* Removes entries of a tag that are in every page they change already. */
static void remove_applied(cl_journal *journal, uint32_t tag)
{
	uint32_t kept = 0;

	for (uint32_t i = 0; i < journal->index_count; i++) {
		const cl_journal_entry *entry = &journal->index[i];

		if (entry->tag != tag || !cl_index_is_applied(journal, entry)) {
			journal->index[kept] = *entry;
			kept++;
		}
	}
	journal->index_count = kept;
}

static cl_journal_status commit(cl_journal *journal, replay *state, uint32_t tag)
{
	remove_applied(journal, tag);
	if (journal->index_count > journal->layout.index_entries) {
		return CL_JOURNAL_FATAL;
	}
	cl_index_commit(journal, tag);
	state->open_tag = CL_NO_TAG;
	return CL_JOURNAL_OK;
}

/* Whether a commit record has all the segments it names. */
static bool is_complete(const cl_journal *journal, const replay *state, const cl_record *record)
{
	uint32_t count;
	uint32_t crc;

	cl_index_summarize(journal, record->tag, &count, &crc);
	return state->open_tag == record->tag && count == record->segment_count && crc == record->segments_crc;
}

/* Notes a valid commit as the last one. */
static void note_commit(const cl_journal *journal, cl_last_commit *last, cl_log_place place, const cl_record *record,
			const original *source)
{
	if (last->tag != record->tag) {
		last->copies = 0;
	}
	if (source->is_copy) {
		last->copies |= cl_log_bit(place.log_sector);
	}

	last->tag = record->tag;
	last->is_segment = record->type == CL_RECORD_SEGMENT;
	last->place = place;
	last->size = record->size;
	last->original_number = source->is_copy ? source->number : journal->log[place.log_sector].number;
	last->original_position = source->is_copy ? source->position : place.position;
	last->has_original = source->is_readable;
}

/* A commit record, or a segment that is a commit of its own. */
static cl_journal_status replay_commit(cl_journal *journal, replay *state, cl_log_place place, const cl_record *record,
				       const original *source)
{
	bool is_segment = record->type == CL_RECORD_SEGMENT;

	if (source->is_copy && state->last->tag == record->tag) {
		/* A copy of the last commit, which an earlier start made. It takes the commit's place. */
		if (is_segment) {
			cl_index_move(journal, record->tag, place);
		}
	} else if (is_segment) {
		TRY(add_entry(journal, record, place));
		TRY(commit(journal, state, record->tag));
	} else if (is_complete(journal, state, record)) {
		TRY(commit(journal, state, record->tag));
	} else {
		return CL_JOURNAL_OK;
	}

	note_commit(journal, state->last, place, record, source);
	return CL_JOURNAL_OK;
}

static void drop_open_transaction(cl_journal *journal, replay *state)
{
	if (state->open_tag != CL_NO_TAG) {
		cl_index_remove_uncommitted(journal, state->open_tag);
		state->open_tag = CL_NO_TAG;
	}
}

static cl_journal_status replay_record(cl_journal *journal, replay *state, cl_log_place place, const cl_record *record)
{
	original source = state->next;

	state->next = (original){0};
	if (record->type == CL_RECORD_RETRY) {
		state->next.is_copy = true;
		state->next.number = record->original_number;
		state->next.position = record->original_position;
		return CL_JOURNAL_OK;
	}

	cl_log_add_tag(journal, place.log_sector, record->tag);
	state->highest_tag = cl_max(state->highest_tag, record->tag);
	TRY(check_original(journal, place, record, &source));

	if (record->tag != state->open_tag) {
		drop_open_transaction(journal, state);
	}

	switch (record->type) {
	case CL_RECORD_SEGMENT:
		if (!record->is_commit) {
			return gather_segment(journal, state, place, record, &source);
		}
		return replay_commit(journal, state, place, record, &source);
	case CL_RECORD_COMMIT:
		return replay_commit(journal, state, place, record, &source);
	case CL_RECORD_CANCEL:
		cl_index_remove_update(journal, record->tag, record->update);
		return CL_JOURNAL_OK;
	default:
		return CL_JOURNAL_OK;
	}
}

/*
 * On overwrite memory, a record that a cut tore may read valid at a later start, after the applications have run
 * without it. A stop written where the sector's log ends makes sure it never does (JNL-33).
 */
static cl_journal_status stop_log(cl_journal *journal, cl_log_place place)
{
	uint8_t bytes[CL_PADDED(CL_SMALL_RECORD_BYTES)];
	uint32_t size = cl_encode_stop(journal, bytes);

	if (place.position + size > journal->flash.sector_size) {
		return CL_JOURNAL_OK;
	}
	cl_tie(bytes, journal->log[place.log_sector].header_crc);
	return cl_settle(journal, cl_log_address(journal, place), bytes, size);
}

/* Reads a sector's records, up to the first place that has none, or a stop. */
static cl_journal_status replay_sector(cl_journal *journal, replay *state, uint32_t log_sector)
{
	cl_log_place place = {log_sector, journal->log_header_size};
	cl_record record;

	TRY(cl_read_record(journal, place, &record));
	while (record.size > 0 && record.type != CL_RECORD_STOP) {
		TRY(replay_record(journal, state, place, &record));
		place.position += record.size;
		TRY(cl_read_record(journal, place, &record));
	}

	/* A retry record without a record behind it changes nothing. */
	state->next = (original){0};
	if (cl_is_overwrite(journal) && record.size == 0) {
		TRY(stop_log(journal, place));
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_replay(cl_journal *journal, cl_last_commit *last)
{
	replay state = {0};
	uint32_t done = 0;

	*last = (cl_last_commit){0};
	state.last = last;

	for (uint32_t i = next_in_order(journal, done); i != CL_NO_SECTOR; i = next_in_order(journal, done)) {
		done |= cl_log_bit(i);
		journal->last_opened = i;
		journal->next_log_number = journal->log[i].number + 1;
		TRY(replay_sector(journal, &state, i));
	}
	drop_open_transaction(journal, &state);

	for (uint32_t i = 0; i < journal->page_count; i++) {
		state.highest_tag = cl_max(state.highest_tag, journal->pages[i].applied);
	}
	journal->next_tag = state.highest_tag + 1;
	return CL_JOURNAL_OK;
}
