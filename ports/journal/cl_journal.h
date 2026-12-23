/*
 * cl_journal.h - the storage journal of ports/journal/README.md: atomic updates, transactions and recovery on raw
 * flash, or on memory written over in place, such as RRAM and MRAM.
 *
 * A port of the working model in src/cardlang/journal/journal.py. tests/journal_check.py checks both against a power
 * cut at every flash operation. There is no heap and no global state: every table has a fixed maximum, below, and a
 * build describes its flash and partitions in a cl_journal_layout (JNL-28).
 */
#ifndef CL_JOURNAL_H
#define CL_JOURNAL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The tables' maximums. A build may define smaller ones. */
#ifndef CL_JOURNAL_MAX_PARTS
#define CL_JOURNAL_MAX_PARTS 16U
#endif
#ifndef CL_JOURNAL_MAX_PAGES
#define CL_JOURNAL_MAX_PAGES 32U
#endif
/* Pages and spares. */
#ifndef CL_JOURNAL_MAX_BASE
#define CL_JOURNAL_MAX_BASE 40U
#endif
/* At most 32, because the journal keeps sets of log sectors in the bits of a word. */
#ifndef CL_JOURNAL_MAX_LOG
#define CL_JOURNAL_MAX_LOG 16U
#endif
#ifndef CL_JOURNAL_MAX_INDEX
#define CL_JOURNAL_MAX_INDEX 128U
#endif
#ifndef CL_JOURNAL_MAX_ALLOWANCE
#define CL_JOURNAL_MAX_ALLOWANCE 64U
#endif
#ifndef CL_JOURNAL_MAX_STAGING
#define CL_JOURNAL_MAX_STAGING 512U
#endif
#ifndef CL_JOURNAL_MAX_UNIT
#define CL_JOURNAL_MAX_UNIT 128U
#endif

/* The largest record has the header of a segment and the staging buffer's bytes, rounded up to the program unit. */
#define CL_JOURNAL_MAX_RECORD (CL_JOURNAL_MAX_STAGING + 20U + CL_JOURNAL_MAX_UNIT)

/* Pages are written in chunks of one program unit, or of as many units as fit into 32 bytes. */
#define CL_JOURNAL_MAX_CHUNK (CL_JOURNAL_MAX_UNIT > 32U ? CL_JOURNAL_MAX_UNIT : 32U)

/** The kinds of memory (JNL-1). */
typedef enum {
	/* Flash: erased a sector at a time, and each program unit programmed once between erases. */
	CL_ERASE_MEMORY = 0,
	/* Memory such as RRAM and MRAM: never erased, and written over in place, a line at a time (JNL-31). */
	CL_OVERWRITE_MEMORY = 1
} cl_memory_kind;

/**
 * The memory (JNL-1). Each call returns 0, or anything else if the device stopped, such as on a power cut. The journal
 * then stops too, and reports CL_JOURNAL_FATAL.
 */
typedef struct {
	uint32_t sector_size;
	uint32_t sector_count;
	/* On overwrite memory, the line. */
	uint32_t program_unit;
	/* A cl_memory_kind. */
	uint8_t kind;
	/* On overwrite memory, 0xFF, what the journal fills padding with. */
	uint8_t erase_value;
	int (*read)(void *ctx, uint32_t address, uint8_t *dst, uint32_t length);
	int (*program)(void *ctx, uint32_t address, const uint8_t *src, uint32_t length);
	/* NULL on overwrite memory. */
	int (*erase)(void *ctx, uint32_t sector);
	void *ctx;
} cl_flash;

/** What a build chooses (JNL-28). */
typedef struct {
	uint32_t partition_count;
	uint32_t partition_sizes[CL_JOURNAL_MAX_PARTS];
	uint32_t log_sectors;
	uint32_t spares;
	uint32_t staging_size;
	uint32_t index_entries;
	/* The most index entries one transaction may take. */
	uint32_t allowance;
	/* The most bytes of records one transaction may write, or 0 for the largest amount that the log allows. */
	uint32_t capacity;
} cl_journal_layout;

typedef enum {
	CL_JOURNAL_OK = 0,
	/* Over the transaction's capacity, its index allowance or the atomic capacity (JNL-14). */
	CL_JOURNAL_TXN_CAPACITY,
	/* The flash failed before the commit, and everything is rolled back (JNL-16). */
	CL_JOURNAL_COMMIT_FAILED,
	/* The journal can't go on (JNL-10, JNL-19, JNL-22, JNL-24), or the flash stopped. */
	CL_JOURNAL_FATAL
} cl_journal_status;

/*
 * The rest of this header is the state of the journal. It's here so that the caller can reserve the memory for it. Only
 * the journal's own files use it.
 */

/** An entry of the index: a segment in the log that isn't in the pages yet (JNL-17). */
typedef struct {
	uint32_t partition;
	uint32_t offset;
	uint32_t length;
	/* Where the segment's data is in the flash. */
	uint32_t address;
	/* The sequence number of the commit that the segment belongs to. */
	uint32_t tag;
	uint32_t crc;
	/* The number of the update within its transaction. */
	uint16_t update;
	/* A cl_entry_state. */
	uint8_t state;
} cl_journal_entry;

/** Where a page's current copy is (JNL-17). */
typedef struct {
	uint32_t sector;
	uint32_t version;
	/* The highest commit sequence number that the copy contains. */
	uint32_t applied;
} cl_journal_page;

/** A sector of the log (JNL-8). */
typedef struct {
	uint32_t number;
	/* The range of the tags of its records. The lowest is above the highest if it has none. */
	uint32_t lowest_tag;
	uint32_t highest_tag;
	/* The CRC of its header, which its records are tied to (JNL-9). */
	uint32_t header_crc;
	/* Whether it has a valid header, and number means something. */
	bool is_valid;
} cl_journal_log_sector;

/** The transaction that is open, or the update on its own, which is a transaction of one update (JNL-12). */
typedef struct {
	uint32_t tag;
	/* What it has written to the log so far. */
	uint32_t bytes;
	uint32_t segments;
	uint32_t next_update;
	/* The flash failed, and the transaction can't commit any more. */
	bool has_failed;
} cl_journal_transaction;

/** The atomic update that is open (JNL-11). */
typedef struct {
	uint32_t partition;
	uint32_t offset;
	uint32_t length;
	uint32_t number;
	/* Segments written so far. */
	uint32_t segments;
	/* Its only segment was written as a commit of its own. */
	bool is_committed;
} cl_journal_update;

typedef struct cl_journal {
	cl_flash flash;
	cl_journal_layout layout;
	/* A flash call failed. */
	bool has_stopped;

	/* What follows from the layout (JNL-29). The sizes are rounded up to the program unit. */
	uint32_t layout_id;
	uint32_t page_header_size;
	uint32_t confirmation_size;
	uint32_t log_header_size;
	uint32_t small_record_size;
	uint32_t page_size;
	uint32_t page_count;
	/* The sectors for pages and spares. The log's sectors come after them. */
	uint32_t base_count;
	uint32_t capacity;
	uint32_t atomic_capacity;
	/* The free log sectors that a transaction needs before it begins. */
	uint32_t sectors_needed;
	uint32_t partition_start[CL_JOURNAL_MAX_PARTS];

	/* The page table, and for each base sector whether it's a spare, and surely erased. */
	cl_journal_page pages[CL_JOURNAL_MAX_PAGES];
	bool is_spare[CL_JOURNAL_MAX_BASE];
	bool is_erased[CL_JOURNAL_MAX_BASE];
	uint32_t last_written;

	/* The log, by log sector: 0 is the first after the base sectors. */
	cl_journal_log_sector log[CL_JOURNAL_MAX_LOG];
	/* The sector that records are appended to, or CL_NO_SECTOR, and where in it. */
	uint32_t current;
	uint32_t position;
	uint32_t last_opened;
	uint32_t next_log_number;
	uint32_t next_tag;

	cl_journal_entry index[CL_JOURNAL_MAX_INDEX];
	uint32_t index_count;

	bool in_transaction;
	bool in_update;
	cl_journal_transaction transaction;
	cl_journal_update update;
	/* Bytes written to the open update that aren't in the log yet, and where in the partition they go. */
	uint8_t staging[CL_JOURNAL_MAX_STAGING];
	uint32_t staging_length;
	uint32_t staging_offset;

	/* A record on its way to the flash, or from it. */
	uint8_t record[CL_JOURNAL_MAX_RECORD];
	/* A piece of a page that is being written. */
	uint8_t chunk[CL_JOURNAL_MAX_CHUNK];
} cl_journal;

/**
 * Recovers the journal (JNL-22), or formats a new region (JNL-6). Nothing else can be called before, or after a
 * CL_JOURNAL_FATAL.
 */
cl_journal_status cl_journal_open(cl_journal *journal, const cl_flash *flash, const cl_journal_layout *layout);

/** Reads length bytes of a partition, with everything committed or done in the open transaction (JNL-18). */
cl_journal_status cl_journal_read(cl_journal *journal, uint32_t partition, uint32_t offset, uint8_t *dst,
				  uint32_t length);

/**
 * Opens an atomic update of a range (JNL-11). Outside a transaction, it commits on its own when it ends. Of an update,
 * all of the bytes written take effect, or none.
 */
cl_journal_status cl_journal_update_begin(cl_journal *journal, uint32_t partition, uint32_t offset, uint32_t length);

/** Writes bytes to the open update. The offset is in the partition, and the range must be in the update's. */
cl_journal_status cl_journal_update_write(cl_journal *journal, uint32_t offset, const uint8_t *src, uint32_t length);

/** Ends the open update. If it fails, and isn't CL_JOURNAL_FATAL, the update has no effect. */
cl_journal_status cl_journal_update_end(cl_journal *journal);

/** Drops the open update, if there is one. */
cl_journal_status cl_journal_update_abort(cl_journal *journal);

/** Opens a transaction (JNL-13): the updates until its end take effect together, or not at all. */
cl_journal_status cl_journal_txn_begin(cl_journal *journal);
cl_journal_status cl_journal_txn_commit(cl_journal *journal);

/** Drops the open transaction with its updates, if there is one. */
cl_journal_status cl_journal_txn_abort(cl_journal *journal);

/** Moves what is in the log into the pages (JNL-19). Not while a transaction or an update is open. */
cl_journal_status cl_journal_checkpoint(cl_journal *journal);

/** Runs a checkpoint if one will be due soon (JNL-21). For a moment when nothing else has to be done. */
cl_journal_status cl_journal_idle(cl_journal *journal);

/** The largest atomic update that always fits (JNL-14), for cl_hal_atomic_capacity. */
uint32_t cl_journal_atomic_capacity(const cl_journal *journal);

#ifdef __cplusplus
}
#endif
#endif
