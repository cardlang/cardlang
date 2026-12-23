/*
 * journal_layout.c - what follows from the flash and the layout a build chose (JNL-28, JNL-29).
 */
#include <limits.h>
#include <stddef.h>

#include "journal_internal.h"

/* A retry record has 16 bits for a place in a sector, and a commit 16 bits for its number of segments. */
#define MAX_SECTOR_SIZE (UINT16_MAX + 1U)
#define MAX_COUNT       UINT16_MAX

#define MIN_LOG_SECTORS 4U

/* Of the log, what a transaction can't use: the current sector, one for a retry, and one for recovery (JNL-14). */
#define SECTORS_KEPT_FREE 3U

#define CONFIRMATIONS 2U

_Static_assert(CL_JOURNAL_MAX_LOG <= sizeof(uint32_t) * CHAR_BIT, "a set of log sectors fits into a word");

static bool is_flash_supported(const cl_flash *flash)
{
	bool has_kind = flash->kind == CL_OVERWRITE_MEMORY || (flash->kind == CL_ERASE_MEMORY && flash->erase != NULL);

	return has_kind && flash->program_unit != 0 && flash->program_unit <= CL_JOURNAL_MAX_UNIT &&
	       flash->sector_size % flash->program_unit == 0 && flash->sector_size <= MAX_SECTOR_SIZE;
}

static bool is_between(uint32_t value, uint32_t min, uint32_t max)
{
	return value >= min && value <= max;
}

static bool is_layout_supported(const cl_journal_layout *layout)
{
	if (!is_between(layout->partition_count, 1, CL_JOURNAL_MAX_PARTS)) {
		return false;
	}
	if (!is_between(layout->log_sectors, MIN_LOG_SECTORS, CL_JOURNAL_MAX_LOG) || layout->spares < 1) {
		return false;
	}
	if (!is_between(layout->staging_size, 1, CL_JOURNAL_MAX_STAGING)) {
		return false;
	}
	return layout->index_entries <= CL_JOURNAL_MAX_INDEX && layout->allowance <= layout->index_entries &&
	       layout->allowance <= cl_min(CL_JOURNAL_MAX_ALLOWANCE, MAX_COUNT);
}

/* The sizes of headers and of a page's content. */
static bool set_sizes(cl_journal *journal)
{
	uint32_t sector_size = journal->flash.sector_size;

	journal->page_header_size = cl_round_up(journal, CL_PAGE_HEADER_BYTES);
	journal->confirmation_size = cl_round_up(journal, CL_CONFIRMATION_BYTES);
	journal->log_header_size = cl_round_up(journal, CL_LOG_HEADER_BYTES);
	journal->small_record_size = cl_round_up(journal, CL_SMALL_RECORD_BYTES);

	uint32_t around_page = journal->page_header_size + CONFIRMATIONS * journal->confirmation_size;

	if (sector_size <= around_page) {
		return false;
	}
	journal->page_size = sector_size - around_page;
	return true;
}

/* Where the partitions start, and how many pages they take. All the sectors together must be the region. */
static bool place_partitions(cl_journal *journal)
{
	const cl_journal_layout *layout = &journal->layout;
	uint32_t total = 0;

	for (uint32_t i = 0; i < layout->partition_count; i++) {
		journal->partition_start[i] = total;
		total += layout->partition_sizes[i];
	}

	journal->page_count = cl_max((total + journal->page_size - 1) / journal->page_size, 1);
	journal->base_count = journal->page_count + layout->spares;
	return journal->page_count <= CL_JOURNAL_MAX_PAGES && journal->base_count <= CL_JOURNAL_MAX_BASE &&
	       journal->base_count + layout->log_sectors == journal->flash.sector_count;
}

/* The largest update whose segments, and a commit if there are several, fit into a transaction. */
static uint32_t find_atomic_capacity(const cl_journal *journal, uint32_t largest_record)
{
	uint32_t atomic_capacity = 0;

	for (uint32_t i = 1; i <= journal->layout.allowance; i++) {
		uint32_t commit = i > 1 ? journal->small_record_size : 0;

		if (i * largest_record + commit <= journal->capacity) {
			atomic_capacity = i * journal->layout.staging_size;
		}
	}
	return atomic_capacity;
}

/* What a transaction may write, and the free sectors it needs for that (JNL-14). */
static bool set_capacities(cl_journal *journal)
{
	const cl_journal_layout *layout = &journal->layout;
	uint32_t largest_record = cl_round_up(journal, CL_SEGMENT_HEADER + layout->staging_size);
	uint32_t payload = journal->flash.sector_size - journal->log_header_size;

	if (payload < largest_record + journal->small_record_size) {
		return false;
	}

	/* What a sector surely takes: a record that doesn't fit leaves less than its own size unused. */
	uint32_t sure_payload = payload - largest_record;
	uint32_t max_capacity = (layout->log_sectors - SECTORS_KEPT_FREE) * sure_payload;

	journal->capacity = layout->capacity != 0 ? layout->capacity : max_capacity;
	if (journal->capacity == 0 || journal->capacity > max_capacity) {
		return false;
	}
	journal->sectors_needed = (journal->capacity + sure_payload - 1) / sure_payload + 1;
	journal->atomic_capacity = find_atomic_capacity(journal, largest_record);
	return true;
}

/* A CRC over everything that decides where data is (JNL-4). */
static void set_layout_id(cl_journal *journal)
{
	const cl_flash *flash = &journal->flash;
	const cl_journal_layout *layout = &journal->layout;
	uint32_t crc = 0;

	crc = cl_crc32_word(crc, flash->kind);
	crc = cl_crc32_word(crc, flash->sector_size);
	crc = cl_crc32_word(crc, flash->program_unit);
	crc = cl_crc32_word(crc, flash->erase_value);
	crc = cl_crc32_word(crc, layout->log_sectors);
	crc = cl_crc32_word(crc, layout->spares);
	crc = cl_crc32_word(crc, layout->staging_size);
	crc = cl_crc32_word(crc, layout->partition_count);
	for (uint32_t i = 0; i < layout->partition_count; i++) {
		crc = cl_crc32_word(crc, layout->partition_sizes[i]);
	}
	journal->layout_id = crc;
}

bool cl_set_layout(cl_journal *journal, const cl_flash *flash, const cl_journal_layout *layout)
{
	if (!is_flash_supported(flash) || !is_layout_supported(layout)) {
		return false;
	}

	journal->flash = *flash;
	journal->layout = *layout;
	if (!set_sizes(journal) || !place_partitions(journal) || !set_capacities(journal)) {
		return false;
	}
	set_layout_id(journal);
	return true;
}
