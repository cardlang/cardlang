/*
 * journal_index.c - the index: the segments in the log that the pages don't have yet, in the order of the log (JNL-17).
 */
#include "journal_internal.h"

void cl_index_pages(const cl_journal *journal, const cl_journal_entry *entry, uint32_t *first, uint32_t *last)
{
	uint32_t start = journal->partition_start[entry->partition] + entry->offset;

	*first = start / journal->page_size;
	*last = (start + cl_max(entry->length, 1) - 1) / journal->page_size;
}

bool cl_index_is_applied(const cl_journal *journal, const cl_journal_entry *entry)
{
	uint32_t first;
	uint32_t last;

	cl_index_pages(journal, entry, &first, &last);
	for (uint32_t i = first; i <= last; i++) {
		if (journal->pages[i].applied < entry->tag) {
			return false;
		}
	}
	return true;
}

/* Where a segment's data is, if the segment is at a place. */
static uint32_t data_address(const cl_journal *journal, cl_log_place place)
{
	return cl_log_address(journal, place) + CL_SEGMENT_HEADER;
}

void cl_index_add(cl_journal *journal, const cl_record *segment, cl_log_place place, cl_entry_state state)
{
	cl_journal_entry *entry = &journal->index[journal->index_count];

	entry->partition = segment->partition;
	entry->offset = segment->offset;
	entry->length = segment->length;
	entry->address = data_address(journal, place);
	entry->tag = segment->tag;
	entry->crc = segment->crc;
	entry->update = (uint16_t)segment->update;
	entry->state = (uint8_t)state;
	journal->index_count++;
}

/* Whether an entry belongs to a transaction that hasn't committed. */
static bool is_uncommitted(const cl_journal_entry *entry, uint32_t tag)
{
	return entry->tag == tag && entry->state != CL_ENTRY_COMMITTED;
}

bool cl_index_has_uncommitted(const cl_journal *journal, uint32_t tag)
{
	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (is_uncommitted(&journal->index[i], tag)) {
			return true;
		}
	}
	return false;
}

void cl_index_remove_uncommitted(cl_journal *journal, uint32_t tag)
{
	uint32_t kept = 0;

	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (!is_uncommitted(&journal->index[i], tag)) {
			journal->index[kept] = journal->index[i];
			kept++;
		}
	}
	journal->index_count = kept;
}

static bool is_of_update(const cl_journal_entry *entry, uint32_t tag, uint32_t update)
{
	return entry->tag == tag && entry->state == CL_ENTRY_OPEN && entry->update == update;
}

void cl_index_remove_update(cl_journal *journal, uint32_t tag, uint32_t update)
{
	uint32_t kept = 0;

	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (!is_of_update(&journal->index[i], tag, update)) {
			journal->index[kept] = journal->index[i];
			kept++;
		}
	}
	journal->index_count = kept;
}

void cl_index_finish_update(cl_journal *journal, uint32_t tag, uint32_t update)
{
	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (is_of_update(&journal->index[i], tag, update)) {
			journal->index[i].state = CL_ENTRY_PENDING;
		}
	}
}

void cl_index_summarize(const cl_journal *journal, uint32_t tag, uint32_t *count, uint32_t *crc)
{
	*count = 0;
	*crc = 0;

	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (is_uncommitted(&journal->index[i], tag)) {
			*crc = cl_crc32_word(*crc, journal->index[i].crc);
			(*count)++;
		}
	}
}

/* Whether all that an entry changes is changed again by one entry of a later commit. */
static bool is_covered(const cl_journal *journal, const cl_journal_entry *entry, uint32_t tag)
{
	for (uint32_t i = 0; i < journal->index_count; i++) {
		const cl_journal_entry *later = &journal->index[i];

		if (later->tag == tag && later->partition == entry->partition && later->offset <= entry->offset &&
		    entry->offset + entry->length <= later->offset + later->length) {
			return true;
		}
	}
	return false;
}

/* Removes committed entries of other tags that the tag's entries cover. */
static void remove_covered(cl_journal *journal, uint32_t tag)
{
	uint32_t kept = 0;

	for (uint32_t i = 0; i < journal->index_count; i++) {
		cl_journal_entry entry = journal->index[i];
		bool is_earlier = entry.state == CL_ENTRY_COMMITTED && entry.tag != tag;

		if (!is_earlier || !is_covered(journal, &entry, tag)) {
			journal->index[kept] = entry;
			kept++;
		}
	}
	journal->index_count = kept;
}

void cl_index_commit(cl_journal *journal, uint32_t tag)
{
	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (journal->index[i].tag == tag) {
			journal->index[i].state = CL_ENTRY_COMMITTED;
		}
	}
	remove_covered(journal, tag);
}

void cl_index_move(cl_journal *journal, uint32_t tag, cl_log_place place)
{
	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (journal->index[i].tag == tag) {
			journal->index[i].address = data_address(journal, place);
		}
	}
}
