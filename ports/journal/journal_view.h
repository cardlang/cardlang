/*
 * journal_view.h - what is in a journal's region, for a demonstration to show: the pages, the log's sectors, and the
 * records of a log sector. It never gives the data that is stored, only where it is and how long.
 *
 * The journal doesn't need this file, and a build without a demonstration leaves it out. Reading changes nothing. The
 * terms are those of README.md.
 */
#ifndef CL_JOURNAL_VIEW_H
#define CL_JOURNAL_VIEW_H

#include "cl_journal.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The region, and where the journal is in it. */
typedef struct {
	/** A cl_memory_kind. */
	uint32_t memory_kind;
	uint32_t sector_size;
	uint32_t program_unit;
	/** The base sectors come first, then the log sectors. */
	uint32_t base_sector_count;
	uint32_t log_sector_count;
	/** The sequence number that the next commit gets. */
	uint32_t next_tag;
} cl_journal_view_region;

/** A base sector: the current copy of a page, or a spare. */
typedef struct {
	bool is_spare;
	/** Of a page. */
	uint32_t page;
	uint32_t version;
	/** The highest sequence number of a commit that the page contains. */
	uint32_t applied;
} cl_journal_view_base_sector;

typedef enum {
	/** Nothing in it is needed any more. */
	CL_JOURNAL_VIEW_FREE = 0,
	/** It has records that aren't in the pages yet. */
	CL_JOURNAL_VIEW_IN_USE = 1,
	/** Records are appended to it. */
	CL_JOURNAL_VIEW_CURRENT = 2
} cl_journal_view_log_state;

/** A log sector. */
typedef struct {
	cl_journal_view_log_state state;
	/** Its log sector number, or 0 if it has none. */
	uint32_t number;
} cl_journal_view_log_sector;

typedef enum {
	/** There is no record: the sector's log ends here. */
	CL_JOURNAL_VIEW_END = 0,
	CL_JOURNAL_VIEW_SEGMENT = 1,
	/** A segment that is a commit of its own. */
	CL_JOURNAL_VIEW_COMMITTED_SEGMENT = 2,
	CL_JOURNAL_VIEW_COMMIT = 3,
	CL_JOURNAL_VIEW_CANCEL = 4,
	CL_JOURNAL_VIEW_RETRY = 5,
	CL_JOURNAL_VIEW_SEAL = 6,
	CL_JOURNAL_VIEW_STOP = 7,
	/** Something is written here that isn't a valid record, such as one that a power cut left half written. The
	 * log ends here too. Only on erase memory, because the end of a log on overwrite memory has old records. */
	CL_JOURNAL_VIEW_BROKEN = 8
} cl_journal_view_type;

/** A record. The fields that its type doesn't have are 0. */
typedef struct {
	cl_journal_view_type type;
	/** Where it starts in its sector, and its size there. */
	uint32_t position;
	uint32_t size;
	/** The sequence number of the commit it belongs to. Not of a retry record or a stop. */
	uint32_t tag;
	/** Of a segment: where its bytes go. Of a retry record, the offset is where the original starts. */
	uint32_t partition;
	uint32_t offset;
	uint32_t length;
	/** Of a commit, its number of segments. Of a cancel, the update. Of a retry record, the original's log sector
	 * number. */
	uint32_t number;
} cl_journal_view_record;

/** Reads the region's state, of a journal that is open. */
void cl_journal_view_get_region(const cl_journal *journal, cl_journal_view_region *region);

/** Reads the state of a base sector, which must be below the region's base_sector_count. */
void cl_journal_view_get_base_sector(const cl_journal *journal, uint32_t sector, cl_journal_view_base_sector *state);

/** Reads the state of a log sector, by its place in the log area, which must be below the region's log_sector_count. */
void cl_journal_view_get_log_sector(const cl_journal *journal, uint32_t log_sector, cl_journal_view_log_sector *state);

/**
 * Reads the first record of a log sector, or the one after another record.
 *
 * @param journal    an open journal.
 * @param log_sector the sector's place in the log area, below the region's log_sector_count.
 * @param record     what was read last, or all zeros for the first record. The next one is written over it. Behind the
 *                   last record, and in a sector without a header, its type is CL_JOURNAL_VIEW_END.
 * @return CL_JOURNAL_FATAL if the memory can't be read, which stops the journal, as any failure to read does.
 */
cl_journal_status cl_journal_view_next_record(cl_journal *journal, uint32_t log_sector, cl_journal_view_record *record);

#ifdef __cplusplus
}
#endif
#endif
