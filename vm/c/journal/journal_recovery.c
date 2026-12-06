/*
 * journal_recovery.c - recovery (JNL-22): what is in the region, which copy of each page counts, and making the last
 * commit safe. Reading the log is in journal_replay.c.
 */
#include "journal_internal.h"

/* How far a copy of a page got, by its confirmations (JNL-7). Of two copies, the higher rank wins, then the version. */
typedef enum {
	RANK_NONE = 0,
	RANK_FIRST = 1,
	RANK_SECOND = 2
} copy_rank;

/* What the headers of all sectors say. The page table and the log's sectors are filled in while they're read. */
typedef struct {
	bool has_log;
	/* Every page copy is as formatting writes it. */
	bool is_new;
	/* Of each page: the rank of the copy in the page table, and whether another one has the same rank and version.
	 */
	uint8_t rank[CL_JOURNAL_MAX_PAGES];
	bool is_ambiguous[CL_JOURNAL_MAX_PAGES];
	/* Of each base sector: it has a copy with a valid confirmation. */
	bool is_confirmed[CL_JOURNAL_MAX_BASE];
} region;

/* Checks the content and the confirmations of a copy with a valid header. */
static cl_journal_status rank_copy(cl_journal *journal, uint32_t sector, const uint8_t *bytes,
				   const cl_page_header *header, copy_rank *rank)
{
	uint8_t confirmation[CL_PADDED(CL_CONFIRMATION_BYTES)];
	uint32_t size = cl_encode_confirmation(journal, bytes, confirmation);
	uint32_t second = cl_address(journal, sector, journal->flash.sector_size - size);
	uint32_t crc = 0;
	bool holds;

	*rank = RANK_NONE;

	TRY(cl_flash_crc(journal, cl_address(journal, sector, journal->page_header_size), journal->page_size, &crc));
	if (crc != header->data_crc) {
		return CL_JOURNAL_OK;
	}

	TRY(cl_flash_holds(journal, second - size, confirmation, size, &holds));
	if (holds) {
		*rank = RANK_FIRST;
		TRY(cl_flash_holds(journal, second, confirmation, size, &holds));
	}
	if (holds) {
		*rank = RANK_SECOND;
	}
	return CL_JOURNAL_OK;
}

/* Puts a copy into the page table, if it's the best one so far. */
static void consider_copy(cl_journal *journal, region *found, uint32_t sector, const cl_page_header *header,
			  copy_rank rank)
{
	cl_journal_page *page = &journal->pages[header->page];
	uint8_t *best_rank = &found->rank[header->page];

	if (rank == RANK_NONE || rank < *best_rank) {
		return;
	}
	if (rank > *best_rank) {
		found->is_ambiguous[header->page] = false;
	} else if (header->version == page->version) {
		found->is_ambiguous[header->page] = true;
		return;
	} else if (header->version < page->version) {
		return;
	}

	*best_rank = (uint8_t)rank;
	page->sector = sector;
	page->version = header->version;
	page->applied = header->applied;
}

static cl_journal_status read_page_copy(cl_journal *journal, region *found, uint32_t sector, const uint8_t *bytes,
					const cl_page_header *header)
{
	copy_rank rank;

	if (sector >= journal->base_count || header->page >= journal->page_count) {
		return CL_JOURNAL_OK;
	}
	if (header->version != 1 || header->applied != 0) {
		found->is_new = false;
	}

	TRY(rank_copy(journal, sector, bytes, header, &rank));
	found->is_confirmed[sector] = rank != RANK_NONE;
	consider_copy(journal, found, sector, header, rank);
	return CL_JOURNAL_OK;
}

static void read_log_sector(cl_journal *journal, region *found, uint32_t sector, const uint8_t *bytes, uint32_t number)
{
	if (sector >= journal->base_count) {
		cl_journal_log_sector *log_sector = &journal->log[sector - journal->base_count];

		log_sector->number = number;
		log_sector->header_crc = cl_log_header_crc(bytes);
		log_sector->is_valid = true;
		found->has_log = true;
	}
}

/* Step 1, for one sector. A valid header of another layout is a region that this build can't use (JNL-24). */
static cl_journal_status read_header(cl_journal *journal, region *found, uint32_t sector)
{
	uint8_t bytes[CL_PAGE_HEADER_BYTES];
	cl_page_header header;
	uint32_t layout_id = 0;
	uint32_t number = 0;

	TRY(cl_flash_read(journal, cl_address(journal, sector, 0), bytes, sizeof bytes));

	bool is_page = cl_decode_page_header(bytes, &header, &layout_id);
	bool is_log = !is_page && cl_decode_log_header(bytes, &number, &layout_id);

	if (!is_page && !is_log) {
		return CL_JOURNAL_OK;
	}
	if (layout_id != journal->layout_id) {
		return CL_JOURNAL_FATAL;
	}
	if (is_page) {
		return read_page_copy(journal, found, sector, bytes, &header);
	}
	read_log_sector(journal, found, sector, bytes, number);
	return CL_JOURNAL_OK;
}

/* The page that a base sector has a valid header for, and the version, or false if it has none. */
static cl_journal_status read_copy_header(cl_journal *journal, uint32_t sector, cl_page_header *header, bool *has_copy)
{
	uint8_t bytes[CL_PAGE_HEADER_BYTES];
	uint32_t layout_id = 0;

	TRY(cl_flash_read(journal, cl_address(journal, sector, 0), bytes, sizeof bytes));
	*has_copy = cl_decode_page_header(bytes, header, &layout_id) && header->page < journal->page_count;
	return CL_JOURNAL_OK;
}

/*
 * Retires the copies of a page other than the chosen one: those with a valid first confirmation, or those without one
 * whose version is above the chosen copy's.
 */
static cl_journal_status retire_copies(cl_journal *journal, const region *found, uint32_t page, bool are_confirmed)
{
	const cl_journal_page *chosen = &journal->pages[page];

	for (uint32_t i = 0; i < journal->base_count; i++) {
		cl_page_header header = {0};
		bool has_copy = false;

		if (i != chosen->sector && found->is_confirmed[i] == are_confirmed) {
			TRY(read_copy_header(journal, i, &header, &has_copy));
		}
		if (has_copy && header.page == page && (are_confirmed || header.version > chosen->version)) {
			TRY(cl_retire(journal, i));
		}
	}
	return CL_JOURNAL_OK;
}

/*
 * Step 3 on overwrite memory, page by page: the other copies with a valid first confirmation are retired, as erase
 * memory erases them, and then those above the chosen copy whose first confirmation doesn't read valid now, since it
 * may at a later start (JNL-32, JNL-33).
 */
static cl_journal_status retire_other_copies(cl_journal *journal, const region *found)
{
	for (uint32_t page = 0; page < journal->page_count; page++) {
		TRY(retire_copies(journal, found, page, true));
		TRY(retire_copies(journal, found, page, false));
	}
	return CL_JOURNAL_OK;
}

/*
 * Overwrite memory, after step 2: every log sector without a valid header gets one, as when it's opened, so that a
 * header a cut left can't turn back into an old one at a later start (JNL-33). They're empty, and free.
 */
static cl_journal_status settle_log_headers(cl_journal *journal)
{
	uint8_t header[CL_PADDED(CL_LOG_HEADER_BYTES)];
	uint32_t number = 0;

	for (uint32_t i = 0; i < journal->layout.log_sectors; i++) {
		if (journal->log[i].is_valid) {
			number = cl_max(number, journal->log[i].number);
		}
	}
	for (uint32_t i = 0; i < journal->layout.log_sectors; i++) {
		cl_journal_log_sector *log_sector = &journal->log[i];

		if (log_sector->is_valid) {
			continue;
		}
		number++;

		uint32_t size = cl_encode_log_header(journal, number, header);

		TRY(cl_settle(journal, cl_address(journal, journal->base_count + i, 0), header, size));
		log_sector->number = number;
		log_sector->header_crc = cl_log_header_crc(header);
		log_sector->is_valid = true;
	}
	return CL_JOURNAL_OK;
}

/* The log sector with the highest number, which was opened last. */
static uint32_t find_last_opened(const cl_journal *journal)
{
	uint32_t last = CL_NO_SECTOR;

	for (uint32_t i = 0; i < journal->layout.log_sectors; i++) {
		bool is_later = last == CL_NO_SECTOR || journal->log[i].number > journal->log[last].number;

		if (journal->log[i].is_valid && is_later) {
			last = i;
		}
	}
	return last;
}

/* The sector that a checkpoint wrote last: of the copies with the highest applied number, that of the highest page. */
static uint32_t find_last_written(const cl_journal *journal)
{
	uint32_t last = 0;

	for (uint32_t i = 1; i < journal->page_count; i++) {
		if (journal->pages[i].applied >= journal->pages[last].applied) {
			last = i;
		}
	}
	return journal->pages[last].sector;
}

/*
 * Step 3: every page needs one copy. The others are erased before anything else is done, because a checkpoint may have
 * freed the log sectors that they would need.
 */
static cl_journal_status choose_pages(cl_journal *journal, const region *found)
{
	for (uint32_t i = 0; i < journal->base_count; i++) {
		journal->is_spare[i] = true;
	}
	for (uint32_t i = 0; i < journal->page_count; i++) {
		if (found->rank[i] == RANK_NONE || found->is_ambiguous[i]) {
			return CL_JOURNAL_FATAL;
		}
		journal->is_spare[journal->pages[i].sector] = false;
	}
	if (cl_is_overwrite(journal)) {
		TRY(retire_other_copies(journal, found));
	}
	for (uint32_t i = 0; i < journal->base_count && !cl_is_overwrite(journal); i++) {
		if (journal->is_spare[i] && found->is_confirmed[i]) {
			TRY(cl_flash_erase(journal, i));
		}
	}

	journal->last_written = find_last_written(journal);
	return CL_JOURNAL_OK;
}

/* Whether something follows the last commit in its sector. Then its program was finished, and it will always read
 * right. On overwrite memory, that's a valid record other than a stop, which recovery wrote (JNL-22 step 5). */
static cl_journal_status is_followed(cl_journal *journal, const cl_last_commit *last, bool *followed)
{
	cl_log_place behind = {last->place.log_sector, last->place.position + last->size};
	bool is_blank = true;

	if (cl_is_overwrite(journal)) {
		cl_record record;

		TRY(cl_read_record(journal, behind, &record));
		*followed = record.size > 0 && record.type != CL_RECORD_STOP;
		return CL_JOURNAL_OK;
	}

	if (behind.position + journal->flash.program_unit <= journal->flash.sector_size) {
		TRY(cl_flash_is_blank(journal, cl_log_address(journal, behind), &is_blank));
	}
	*followed = !is_blank;
	return CL_JOURNAL_OK;
}

/* Frees the sectors that only have copies of the last commit, which isn't lost while its original can be read. */
static void release_copies(cl_journal *journal, const cl_last_commit *last)
{
	for (uint32_t i = 0; i < journal->layout.log_sectors; i++) {
		bool has_copy = (last->copies & cl_log_bit(i)) != 0;

		if (has_copy && journal->log[i].lowest_tag == last->tag && journal->log[i].highest_tag == last->tag) {
			cl_log_release(journal, i);
		}
	}
}

/*
 * Writes the last commit, which is in journal->record, into a fresh sector: a retry record, the copy, and a seal. The
 * seal shows the next start that the copy is complete, so it doesn't matter whether the seal itself reads back.
 */
static cl_journal_status write_copy(cl_journal *journal, const cl_last_commit *last, bool *is_written)
{
	uint8_t bytes[CL_PADDED(CL_SMALL_RECORD_BYTES)];
	uint32_t size = cl_encode_retry(journal, last->original_number, last->original_position, bytes);
	cl_encoded small = {bytes, size, last->tag};
	cl_encoded copy = {journal->record, last->size, last->tag};
	cl_write_result result;
	cl_log_place small_place;
	cl_log_place copy_place = {0};

	TRY(cl_log_write(journal, &small, copy.size, &result, &small_place));
	if (result == CL_WRITE_OK) {
		TRY(cl_log_write(journal, &copy, journal->small_record_size, &result, &copy_place));
	}
	*is_written = result == CL_WRITE_OK;
	if (!*is_written) {
		return CL_JOURNAL_OK;
	}

	small.size = cl_encode_seal(journal, last->tag, bytes);
	TRY(cl_log_write(journal, &small, 0, &result, &small_place));

	if (last->is_segment) {
		cl_index_move(journal, last->tag, copy_place);
	}
	return CL_JOURNAL_OK;
}

/* Step 5: copies the last commit, whose program the power may have cut, so that it reads right now and maybe not later.
 */
static cl_journal_status copy_last_commit(cl_journal *journal, const cl_last_commit *last)
{
	TRY(cl_flash_read(journal, cl_log_address(journal, last->place), journal->record, last->size));
	cl_tie(journal->record, journal->log[last->place.log_sector].header_crc);

	if (last->has_original) {
		release_copies(journal, last);
	}
	if (cl_log_count_free(journal) == 0) {
		TRY(cl_checkpoint(journal, last->tag));
	}

	for (uint32_t i = 0; i <= journal->layout.log_sectors; i++) {
		bool is_open;
		bool is_written;

		TRY(cl_log_open_sector(journal, &is_open));
		if (!is_open) {
			return CL_JOURNAL_FATAL;
		}

		uint32_t fresh = journal->current;

		TRY(write_copy(journal, last, &is_written));
		if (is_written) {
			return CL_JOURNAL_OK;
		}
		/* The sector has nothing but this attempt. */
		cl_log_release(journal, fresh);
	}
	return CL_JOURNAL_FATAL;
}

/* Step 6: a fresh sector to go on in, since nothing is ever appended to a sector found at a start. */
static cl_journal_status open_fresh_sector(cl_journal *journal)
{
	bool is_open;

	TRY(cl_log_open_sector(journal, &is_open));
	if (!is_open) {
		TRY(cl_checkpoint(journal, CL_NO_TAG));
		TRY(cl_log_open_sector(journal, &is_open));
	}
	return is_open ? CL_JOURNAL_OK : CL_JOURNAL_FATAL;
}

cl_journal_status cl_recover(cl_journal *journal)
{
	region found = {0};
	cl_last_commit last;
	bool is_safe = true;

	found.is_new = true;
	for (uint32_t i = 0; i < journal->flash.sector_count; i++) {
		TRY(read_header(journal, &found, i));
	}

	/* Step 2: without a log, the region is new, or its format was cut short, or the log is lost (JNL-24). */
	if (!found.has_log) {
		return found.is_new ? cl_format(journal) : CL_JOURNAL_FATAL;
	}

	uint32_t last_opened = find_last_opened(journal);

	if (cl_is_overwrite(journal)) {
		TRY(settle_log_headers(journal));
	}
	TRY(choose_pages(journal, &found));
	TRY(cl_replay(journal, &last));
	if (cl_is_overwrite(journal)) {
		journal->last_opened = last_opened;
	}

	if (last.tag != CL_NO_TAG) {
		TRY(is_followed(journal, &last, &is_safe));
	}
	return is_safe ? open_fresh_sector(journal) : copy_last_commit(journal, &last);
}
