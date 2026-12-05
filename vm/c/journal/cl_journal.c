/*
 * cl_journal.c - the journal's functions (cl_journal.h): updates, transactions and reading. journal_internal.h says
 * what the other files have.
 */
#include "cl_journal.h"

#include <string.h>

#include "journal_internal.h"

/* An idle checkpoint runs when the log or the index is more than half full (JNL-21). */
#define HALF 2U

cl_journal_status cl_journal_open(cl_journal *journal, const cl_flash *flash, const cl_journal_layout *layout)
{
	memset(journal, 0, sizeof *journal);
	journal->current = CL_NO_SECTOR;
	if (!cl_set_layout(journal, flash, layout)) {
		return CL_JOURNAL_FATAL;
	}

	for (uint32_t i = 0; i < layout->log_sectors; i++) {
		cl_log_release(journal, i);
	}
	return cl_recover(journal);
}

uint32_t cl_journal_atomic_capacity(const cl_journal *journal)
{
	return journal->atomic_capacity;
}

/* Whether a range is in a partition of the layout. */
static bool is_in_partition(const cl_journal *journal, uint32_t partition, uint32_t offset, uint32_t length)
{
	if (partition >= journal->layout.partition_count) {
		return false;
	}

	uint32_t size = journal->layout.partition_sizes[partition];

	return offset <= size && length <= size - offset;
}

/*
 * Transactions and updates (JNL-11 to JNL-14). An update outside a transaction is a transaction of its own.
 */

static bool has_room(const cl_journal *journal)
{
	return cl_log_count_free(journal) >= journal->sectors_needed &&
	       journal->layout.index_entries - journal->index_count >= journal->layout.allowance;
}

/* Makes room for a transaction of any size, and takes its sequence number. */
static cl_journal_status begin_transaction(cl_journal *journal)
{
	if (!has_room(journal)) {
		TRY(cl_checkpoint(journal, CL_NO_TAG));
	}
	if (!has_room(journal)) {
		return CL_JOURNAL_FATAL;
	}

	memset(&journal->transaction, 0, sizeof journal->transaction);
	journal->transaction.tag = journal->next_tag;
	journal->next_tag++;
	return CL_JOURNAL_OK;
}

/* Writes the commit record for what the transaction has in the index. */
static cl_journal_status commit_transaction(cl_journal *journal)
{
	uint32_t tag = journal->transaction.tag;
	uint32_t count;
	uint32_t crc;
	bool is_written;
	cl_log_place place;

	cl_index_summarize(journal, tag, &count, &crc);

	uint32_t size = cl_encode_commit(journal, tag, count, crc, journal->record);
	cl_encoded record = {journal->record, size, tag};

	TRY(cl_log_append(journal, &record, &is_written, &place));
	if (!is_written) {
		/* A commit that may be there or not, and nothing can decide it (JNL-10). */
		return CL_JOURNAL_FATAL;
	}
	cl_index_commit(journal, tag);
	return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_txn_begin(cl_journal *journal)
{
	if (journal->has_stopped || journal->in_transaction || journal->in_update) {
		return CL_JOURNAL_FATAL;
	}
	TRY(begin_transaction(journal));
	journal->in_transaction = true;
	return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_txn_commit(cl_journal *journal)
{
	if (journal->has_stopped || !journal->in_transaction || journal->in_update) {
		return CL_JOURNAL_FATAL;
	}
	journal->in_transaction = false;

	if (journal->transaction.has_failed) {
		cl_index_remove_uncommitted(journal, journal->transaction.tag);
		return CL_JOURNAL_COMMIT_FAILED;
	}
	return cl_index_has_uncommitted(journal, journal->transaction.tag) ? commit_transaction(journal)
									   : CL_JOURNAL_OK;
}

cl_journal_status cl_journal_txn_abort(cl_journal *journal)
{
	if (!journal->in_transaction) {
		return CL_JOURNAL_OK;
	}
	TRY(cl_journal_update_abort(journal));
	cl_index_remove_uncommitted(journal, journal->transaction.tag);
	journal->in_transaction = false;
	return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_update_begin(cl_journal *journal, uint32_t partition, uint32_t offset, uint32_t length)
{
	if (journal->has_stopped || journal->in_update || !is_in_partition(journal, partition, offset, length)) {
		return CL_JOURNAL_FATAL;
	}
	if (length > journal->atomic_capacity) {
		return CL_JOURNAL_TXN_CAPACITY;
	}
	if (!journal->in_transaction) {
		TRY(begin_transaction(journal));
	}

	memset(&journal->update, 0, sizeof journal->update);
	journal->update.partition = partition;
	journal->update.offset = offset;
	journal->update.length = length;
	journal->update.number = journal->transaction.next_update;
	journal->transaction.next_update++;
	journal->staging_length = 0;
	journal->in_update = true;
	return CL_JOURNAL_OK;
}

/* Adds a segment to what the transaction has written, if it's allowed to write that much. */
static bool take_room(cl_journal *journal, uint32_t size)
{
	cl_journal_transaction *transaction = &journal->transaction;

	transaction->bytes += size;
	transaction->segments++;
	return transaction->bytes <= journal->capacity && transaction->segments <= journal->layout.allowance &&
	       journal->index_count < journal->layout.index_entries;
}

/* The segment for what is in the staging buffer. */
static cl_record staged_segment(const cl_journal *journal, bool is_commit)
{
	cl_record segment = {0};

	segment.type = CL_RECORD_SEGMENT;
	segment.tag = journal->transaction.tag;
	segment.update = journal->update.number;
	segment.partition = journal->update.partition;
	segment.offset = journal->staging_offset;
	segment.length = journal->staging_length;
	segment.is_commit = is_commit;
	return segment;
}

/* Writes the staging buffer to the log as a segment. An update on its own that needs only one segment commits with it.
 */
static cl_journal_status flush_staging(cl_journal *journal, bool is_last)
{
	bool is_commit = is_last && !journal->in_transaction && journal->update.segments == 0;
	cl_record segment = staged_segment(journal, is_commit);
	bool is_written;
	cl_log_place place;

	journal->staging_length = 0;
	if (segment.length == 0 || journal->transaction.has_failed) {
		return CL_JOURNAL_OK;
	}

	uint32_t size = cl_encode_segment(journal, &segment, journal->staging, journal->record);
	cl_encoded record = {journal->record, size, segment.tag};

	if (!take_room(journal, size)) {
		return CL_JOURNAL_TXN_CAPACITY;
	}
	TRY(cl_log_append(journal, &record, &is_written, &place));
	if (!is_written) {
		/* A failed commit can't be undone (JNL-10). Without one, the transaction writes nothing more, and
		 * fails. */
		journal->transaction.has_failed = true;
		return is_commit ? CL_JOURNAL_FATAL : CL_JOURNAL_OK;
	}

	cl_index_add(journal, &segment, place, CL_ENTRY_OPEN);
	journal->update.segments++;
	if (is_commit) {
		cl_index_commit(journal, segment.tag);
		journal->update.is_committed = true;
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_update_write(cl_journal *journal, uint32_t offset, const uint8_t *src, uint32_t length)
{
	const cl_journal_update *update = &journal->update;

	if (journal->has_stopped || !journal->in_update || offset < update->offset) {
		return CL_JOURNAL_FATAL;
	}
	if (offset - update->offset > update->length || length > update->length - (offset - update->offset)) {
		return CL_JOURNAL_FATAL;
	}

	for (uint32_t i = 0; i < length; i++) {
		bool is_next = offset + i == journal->staging_offset + journal->staging_length;

		if (!is_next || journal->staging_length == journal->layout.staging_size) {
			TRY(flush_staging(journal, false));
		}
		if (journal->staging_length == 0) {
			journal->staging_offset = offset + i;
		}
		journal->staging[journal->staging_length] = src[i];
		journal->staging_length++;
	}
	return CL_JOURNAL_OK;
}

/* Tells recovery that the segments of the open update don't count, although the transaction goes on (JNL-13). */
static cl_journal_status cancel_update(cl_journal *journal)
{
	uint32_t tag = journal->transaction.tag;
	uint32_t size = cl_encode_cancel(journal, tag, journal->update.number, journal->record);
	cl_encoded record = {journal->record, size, tag};
	bool is_written;
	cl_log_place place;

	TRY(cl_log_append(journal, &record, &is_written, &place));
	if (!is_written) {
		journal->transaction.has_failed = true;
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_update_abort(cl_journal *journal)
{
	if (!journal->in_update) {
		return CL_JOURNAL_OK;
	}
	cl_index_remove_update(journal, journal->transaction.tag, journal->update.number);
	journal->in_update = false;

	bool needs_cancel = journal->in_transaction && journal->update.segments > 0 && !journal->transaction.has_failed;

	return needs_cancel ? cancel_update(journal) : CL_JOURNAL_OK;
}

/* Ends an update that is a transaction of its own. */
static cl_journal_status commit_update(cl_journal *journal)
{
	if (journal->transaction.has_failed) {
		cl_index_remove_uncommitted(journal, journal->transaction.tag);
		return CL_JOURNAL_COMMIT_FAILED;
	}
	if (journal->update.segments == 0 || journal->update.is_committed) {
		return CL_JOURNAL_OK;
	}
	return commit_transaction(journal);
}

cl_journal_status cl_journal_update_end(cl_journal *journal)
{
	if (journal->has_stopped || !journal->in_update) {
		return CL_JOURNAL_FATAL;
	}

	cl_journal_status status = flush_staging(journal, true);

	if (status == CL_JOURNAL_FATAL) {
		return status;
	}
	if (status != CL_JOURNAL_OK) {
		TRY(cl_journal_update_abort(journal));
		return status;
	}

	journal->in_update = false;
	if (journal->in_transaction) {
		cl_index_finish_update(journal, journal->transaction.tag, journal->update.number);
		return CL_JOURNAL_OK;
	}
	return commit_update(journal);
}

cl_journal_status cl_journal_checkpoint(cl_journal *journal)
{
	if (journal->in_transaction || journal->in_update) {
		return CL_JOURNAL_FATAL;
	}
	return cl_checkpoint(journal, CL_NO_TAG);
}

cl_journal_status cl_journal_idle(cl_journal *journal)
{
	if (journal->in_transaction || journal->in_update) {
		return CL_JOURNAL_OK;
	}

	bool is_log_full = HALF * cl_log_count_free(journal) < journal->layout.log_sectors - 1;
	bool is_index_full = HALF * journal->index_count > journal->layout.index_entries;

	return is_log_full || is_index_full ? cl_checkpoint(journal, CL_NO_TAG) : CL_JOURNAL_OK;
}

/*
 * Reading (JNL-18): the pages, with the index laid over them in the order of the log.
 */

/* A read of a range of a partition. */
typedef struct {
	uint32_t partition;
	uint32_t offset;
	uint32_t length;
	uint8_t *dst;
} read_request;

/* The part of a range that is in one page. */
typedef struct {
	uint32_t page;
	uint32_t offset;
	uint32_t length;
} page_part;

/* The first part of length bytes of a partition, up to the end of a page. */
static page_part first_part(const cl_journal *journal, uint32_t partition, uint32_t offset, uint32_t length)
{
	uint32_t start = journal->partition_start[partition] + offset;
	page_part part;

	part.page = start / journal->page_size;
	part.offset = start % journal->page_size;
	part.length = cl_min(length, journal->page_size - part.offset);
	return part;
}

static cl_journal_status read_pages(cl_journal *journal, const read_request *request)
{
	uint32_t done = 0;

	while (done < request->length) {
		page_part part =
			first_part(journal, request->partition, request->offset + done, request->length - done);
		uint32_t position = journal->page_header_size + part.offset;
		uint32_t address = cl_address(journal, journal->pages[part.page].sector, position);

		TRY(cl_flash_read(journal, address, request->dst + done, part.length));
		done += part.length;
	}
	return CL_JOURNAL_OK;
}

/* Reads what an entry changes of the range, except in pages that already have the change. */
static cl_journal_status read_entry(cl_journal *journal, const cl_journal_entry *entry, const read_request *request)
{
	uint32_t begin = cl_max(request->offset, entry->offset);
	uint32_t end = cl_min(request->offset + request->length, entry->offset + entry->length);

	while (begin < end) {
		page_part part = first_part(journal, entry->partition, begin, end - begin);
		bool is_applied = entry->state == CL_ENTRY_COMMITTED && entry->tag <= journal->pages[part.page].applied;

		if (!is_applied) {
			TRY(cl_flash_read(journal, entry->address + (begin - entry->offset),
					  request->dst + (begin - request->offset), part.length));
		}
		begin += part.length;
	}
	return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_read(cl_journal *journal, uint32_t partition, uint32_t offset, uint8_t *dst,
				  uint32_t length)
{
	read_request request = {partition, offset, length, dst};

	if (journal->has_stopped || !is_in_partition(journal, partition, offset, length)) {
		return CL_JOURNAL_FATAL;
	}

	TRY(read_pages(journal, &request));
	for (uint32_t i = 0; i < journal->index_count; i++) {
		const cl_journal_entry *entry = &journal->index[i];

		/* An open update is invisible to reads (HAL-20). */
		if (entry->state != CL_ENTRY_OPEN && entry->partition == partition) {
			TRY(read_entry(journal, entry, &request));
		}
	}
	return CL_JOURNAL_OK;
}
