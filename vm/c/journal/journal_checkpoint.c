/*
 * journal_checkpoint.c - writing pages: checkpoints (JNL-19), and formatting a new region (JNL-6).
 */
#include "journal_internal.h"

/* How often a page is written before the flash counts as failing. */
#define WRITE_ATTEMPTS 2U

/* The content of a page is written in chunks of about this size, or of one program unit if that's larger. */
#define CHUNK_SIZE 32U

/* A new copy of a page: the old copy, with the changes laid over it that it doesn't have. */
typedef struct {
	uint32_t page;
	uint32_t version;
	uint32_t applied;
	/* Where the old copy is, or CL_NO_SECTOR for a page of zeros. */
	uint32_t old_sector;
	uint32_t old_applied;
	/* A commit that stays in the log, or CL_NO_TAG. */
	uint32_t kept_tag;
} page_copy;

/* Whether a checkpoint moves an entry into the pages. */
static bool is_folded(const cl_journal_entry *entry, uint32_t kept_tag)
{
	return entry->state == CL_ENTRY_COMMITTED && entry->tag != kept_tag;
}

static uint32_t chunk_size(const cl_journal *journal)
{
	uint32_t unit = journal->flash.program_unit;

	return unit > CHUNK_SIZE ? unit : CHUNK_SIZE / unit * unit;
}

/* Lays what an entry changes over a chunk, which holds the bytes from start on, counted over all partitions. */
static cl_journal_status overlay(cl_journal *journal, const cl_journal_entry *entry, uint32_t start, uint32_t length)
{
	uint32_t entry_start = journal->partition_start[entry->partition] + entry->offset;
	uint32_t begin = cl_max(entry_start, start);
	uint32_t end = cl_min(entry_start + entry->length, start + length);

	if (begin >= end) {
		return CL_JOURNAL_OK;
	}
	return cl_flash_read(journal, entry->address + (begin - entry_start), journal->chunk + (begin - start),
			     end - begin);
}

/* Puts a chunk of a page's new content into journal->chunk. */
static cl_journal_status build_chunk(cl_journal *journal, const page_copy *copy, uint32_t offset, uint32_t length)
{
	uint32_t start = copy->page * journal->page_size + offset;

	if (copy->old_sector == CL_NO_SECTOR) {
		for (uint32_t i = 0; i < length; i++) {
			journal->chunk[i] = 0;
		}
	} else {
		uint32_t address = cl_address(journal, copy->old_sector, journal->page_header_size + offset);

		TRY(cl_flash_read(journal, address, journal->chunk, length));
	}

	for (uint32_t i = 0; i < journal->index_count; i++) {
		const cl_journal_entry *entry = &journal->index[i];

		if (is_folded(entry, copy->kept_tag) && entry->tag > copy->old_applied) {
			TRY(overlay(journal, entry, start, length));
		}
	}
	return CL_JOURNAL_OK;
}

static cl_journal_status write_content(cl_journal *journal, uint32_t sector, const page_copy *copy, uint32_t *crc)
{
	uint32_t size = chunk_size(journal);

	*crc = 0;
	for (uint32_t offset = 0; offset < journal->page_size; offset += size) {
		uint32_t length = cl_min(journal->page_size - offset, size);
		uint32_t address = cl_address(journal, sector, journal->page_header_size + offset);

		TRY(build_chunk(journal, copy, offset, length));
		*crc = cl_crc32(*crc, journal->chunk, length);
		TRY(cl_flash_program(journal, address, journal->chunk, length));
	}
	return CL_JOURNAL_OK;
}

static cl_journal_status check_content(cl_journal *journal, uint32_t sector, const page_copy *copy, bool *holds)
{
	uint32_t size = chunk_size(journal);

	*holds = true;
	for (uint32_t offset = 0; offset < journal->page_size && *holds; offset += size) {
		uint32_t length = cl_min(journal->page_size - offset, size);
		uint32_t address = cl_address(journal, sector, journal->page_header_size + offset);

		TRY(build_chunk(journal, copy, offset, length));
		TRY(cl_flash_holds(journal, address, journal->chunk, length, holds));
	}
	return CL_JOURNAL_OK;
}

/* Writes the first confirmation, and the second only once the first reads back (JNL-7). */
static cl_journal_status confirm(cl_journal *journal, uint32_t sector, const uint8_t *page_header, bool *holds)
{
	uint8_t confirmation[CL_PADDED(CL_CONFIRMATION_BYTES)];
	uint32_t size = cl_encode_confirmation(journal, page_header, confirmation);
	uint32_t second = cl_address(journal, sector, journal->flash.sector_size - size);

	TRY(cl_flash_program_checked(journal, second - size, confirmation, size, holds));
	if (*holds) {
		TRY(cl_flash_program_checked(journal, second, confirmation, size, holds));
	}
	return CL_JOURNAL_OK;
}

/* Writes a copy of a page into an erased sector. The header comes after the content, and is programmed before any of it
 * is checked. */
static cl_journal_status write_copy(cl_journal *journal, uint32_t sector, const page_copy *copy, bool *holds)
{
	uint8_t bytes[CL_PADDED(CL_PAGE_HEADER_BYTES)];
	cl_page_header header = {copy->page, copy->version, copy->applied, 0};
	uint32_t header_address = cl_address(journal, sector, 0);

	TRY(write_content(journal, sector, copy, &header.data_crc));

	uint32_t size = cl_encode_page_header(journal, &header, bytes);

	TRY(cl_flash_program(journal, header_address, bytes, size));
	TRY(check_content(journal, sector, copy, holds));
	if (*holds) {
		TRY(cl_flash_holds(journal, header_address, bytes, size, holds));
	}
	return *holds ? confirm(journal, sector, bytes, holds) : CL_JOURNAL_OK;
}

/* Enters a new copy in the page table. */
static void use_copy(cl_journal *journal, uint32_t sector, const page_copy *copy)
{
	cl_journal_page *page = &journal->pages[copy->page];

	page->sector = sector;
	page->version = copy->version;
	page->applied = copy->applied;
	journal->is_spare[sector] = false;
	journal->is_erased[sector] = false;
	journal->last_written = sector;
}

/* The next spare after the sector written last, so that they're all used in turn (JNL-27). */
static uint32_t next_spare(const cl_journal *journal)
{
	for (uint32_t i = 1; i <= journal->base_count; i++) {
		uint32_t sector = (journal->last_written + i) % journal->base_count;

		if (journal->is_spare[sector]) {
			return sector;
		}
	}
	return CL_NO_SECTOR;
}

/* Erases a base sector, or retires it on overwrite memory (JNL-32), so that it's no copy of a page any more. */
static cl_journal_status stop_counting(cl_journal *journal, uint32_t sector)
{
	return cl_is_overwrite(journal) ? cl_retire(journal, sector) : cl_flash_erase(journal, sector);
}

/* Writes a copy into a spare, and into another one if it doesn't read back. */
static cl_journal_status write_to_spare(cl_journal *journal, const page_copy *copy)
{
	for (uint32_t i = 0; i < WRITE_ATTEMPTS; i++) {
		uint32_t sector = next_spare(journal);
		bool holds;

		if (sector == CL_NO_SECTOR) {
			return CL_JOURNAL_FATAL;
		}
		/* Overwrite memory writes a spare as it is (JNL-32). */
		if (!cl_is_overwrite(journal) && !journal->is_erased[sector]) {
			TRY(cl_flash_erase(journal, sector));
		}
		journal->is_erased[sector] = false;

		TRY(write_copy(journal, sector, copy, &holds));
		if (holds) {
			use_copy(journal, sector, copy);
			return CL_JOURNAL_OK;
		}

		/* A failed copy stops counting before anything else, so that no start can take it for the page. */
		TRY(stop_counting(journal, sector));
		journal->last_written = sector;
	}
	return CL_JOURNAL_FATAL;
}

/* Whether a checkpoint changes a page. */
static bool has_changes(const cl_journal *journal, uint32_t page, uint32_t kept_tag)
{
	for (uint32_t i = 0; i < journal->index_count; i++) {
		const cl_journal_entry *entry = &journal->index[i];
		uint32_t first;
		uint32_t last;

		cl_index_pages(journal, entry, &first, &last);
		if (is_folded(entry, kept_tag) && entry->tag > journal->pages[page].applied && first <= page &&
		    page <= last) {
			return true;
		}
	}
	return false;
}

/* The highest tag that a checkpoint moves into the pages, or CL_NO_TAG if there is nothing to move. */
static uint32_t highest_folded_tag(const cl_journal *journal, uint32_t kept_tag)
{
	uint32_t highest = CL_NO_TAG;

	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (is_folded(&journal->index[i], kept_tag)) {
			highest = cl_max(highest, journal->index[i].tag);
		}
	}
	return highest;
}

static void remove_folded(cl_journal *journal, uint32_t kept_tag)
{
	uint32_t kept = 0;

	for (uint32_t i = 0; i < journal->index_count; i++) {
		if (!is_folded(&journal->index[i], kept_tag)) {
			journal->index[kept] = journal->index[i];
			kept++;
		}
	}
	journal->index_count = kept;
}

cl_journal_status cl_checkpoint(cl_journal *journal, uint32_t kept_tag)
{
	uint32_t applied = highest_folded_tag(journal, kept_tag);

	if (applied == CL_NO_TAG) {
		return CL_JOURNAL_OK;
	}

	for (uint32_t i = 0; i < journal->page_count; i++) {
		cl_journal_page old = journal->pages[i];
		page_copy copy = {i, old.version + 1, applied, old.sector, old.applied, kept_tag};

		if (has_changes(journal, i, kept_tag)) {
			TRY(write_to_spare(journal, &copy));
			TRY(stop_counting(journal, old.sector));
			journal->is_spare[old.sector] = true;
		}
	}

	remove_folded(journal, kept_tag);
	return CL_JOURNAL_OK;
}

/* Writes a page of zeros into the sector with its own number, and again if it doesn't read back. */
static cl_journal_status format_page(cl_journal *journal, uint32_t page)
{
	page_copy copy = {page, 1, 0, CL_NO_SECTOR, 0, CL_NO_TAG};
	bool holds;

	TRY(write_copy(journal, page, &copy, &holds));
	if (!holds) {
		TRY(stop_counting(journal, page));
		TRY(write_copy(journal, page, &copy, &holds));
	}
	if (!holds) {
		return CL_JOURNAL_FATAL;
	}
	use_copy(journal, page, &copy);
	return CL_JOURNAL_OK;
}

cl_journal_status cl_format(cl_journal *journal)
{
	bool is_open;

	for (uint32_t i = 0; i < journal->flash.sector_count; i++) {
		TRY(cl_is_overwrite(journal) ? cl_retire(journal, i) : cl_flash_erase(journal, i));
	}
	for (uint32_t i = 0; i < journal->base_count; i++) {
		journal->is_spare[i] = true;
	}
	for (uint32_t i = 0; i < journal->page_count; i++) {
		TRY(format_page(journal, i));
	}

	journal->last_opened = journal->layout.log_sectors - 1;
	journal->next_log_number = 1;
	journal->next_tag = 1;
	TRY(cl_log_open_sector(journal, &is_open));
	return is_open ? CL_JOURNAL_OK : CL_JOURNAL_FATAL;
}
