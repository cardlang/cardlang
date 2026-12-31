/*
 * journal_client.h - the normal world's client of the two calls of a demo build (CARDLANG_TFM_DEMO), which show the
 * storage journal and cut the power at a commit. ports/journal/README.md describes the journal.
 */
#ifndef CARDLANG_JOURNAL_CLIENT_H
#define CARDLANG_JOURNAL_CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#include "psa/client.h"

/* The most sectors that a region can have, as cl_journal.h sets them. */
#define CL_REGION_MAX_BASE 40U
#define CL_REGION_MAX_LOG  16U

/** The kinds of memory. */
typedef enum {
	CL_REGION_FLASH = 0,
	/** RRAM or MRAM. */
	CL_REGION_OVERWRITE_MEMORY = 1
} cl_region_memory;

/** A base sector: the current copy of a page, or a spare. */
typedef struct {
	bool has_page;
	uint32_t page;
	uint32_t version;
	/** The highest number of a commit that the page contains. */
	uint32_t applied;
} cl_base_sector;

typedef enum {
	CL_LOG_SECTOR_FREE = 0,
	CL_LOG_SECTOR_IN_USE = 1,
	/** Records are appended to it. */
	CL_LOG_SECTOR_CURRENT = 2
} cl_log_sector_state;

typedef struct {
	uint32_t state;
	/** Log sectors are numbered in the order they're opened. 0 if it has no number. */
	uint32_t number;
} cl_log_sector;

/** The journal's region: base sectors, then log sectors. */
typedef struct {
	uint32_t memory;
	uint32_t sector_size;
	uint32_t program_unit;
	uint32_t base_count;
	uint32_t log_count;
	uint32_t next_commit;
	cl_base_sector base[CL_REGION_MAX_BASE];
	cl_log_sector log[CL_REGION_MAX_LOG];
} cl_region;

typedef enum {
	CL_LOG_SEGMENT = 1,
	/** A segment that is a commit of its own. */
	CL_LOG_COMMITTED_SEGMENT = 2,
	CL_LOG_COMMIT = 3,
	CL_LOG_CANCEL = 4,
	CL_LOG_RETRY = 5,
	CL_LOG_SEAL = 6,
	CL_LOG_STOP = 7,
	/** Something that isn't a valid record. */
	CL_LOG_BROKEN = 8
} cl_log_record_type;

/** A record of the log. journal_view.h in ports/journal/ describes the fields. */
typedef struct {
	uint32_t type;
	uint32_t position;
	uint32_t size;
	uint32_t commit;
	uint32_t partition;
	uint32_t offset;
	uint32_t length;
	uint32_t number;
} cl_log_record;

/** Reads the region's state. PSA_ERROR_NOT_SUPPORTED if the partition isn't a demo build. */
psa_status_t cl_journal_read_region(cl_region *region);

/**
 * Reads records of a log sector.
 *
 * @param log_sector the sector's place among the log sectors.
 * @param first      which record to begin with, 0 for the sector's first.
 * @param records    where they go.
 * @param room       how many fit there, at most.
 * @param count      how many there were. Fewer than fit means that the sector has no more.
 */
psa_status_t cl_journal_read_records(uint32_t log_sector, uint32_t first, cl_log_record *records, uint32_t room,
				     uint32_t *count);

/** Has the power cut in the middle of a commit. Its place is 1 for the next commit from now, 2 for the one after it. */
psa_status_t cl_journal_cut_commit(uint32_t place);

#endif
