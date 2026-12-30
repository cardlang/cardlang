/*
 * journal_internal.h - what the files of the journal share. Not public.
 *
 * - journal_flash.c: the flash, and what is at a place in it;
 * - journal_record.c: the headers and records as bytes (JNL-7 to JNL-9);
 * - journal_log.c: free log sectors, and appending to the log (JNL-8, JNL-10);
 * - journal_index.c: the index of the segments that aren't in the pages yet (JNL-17);
 * - journal_checkpoint.c: writing pages, checkpoints and formatting (JNL-6, JNL-19);
 * - journal_replay.c: reading the log at a start (JNL-22 step 4);
 * - journal_recovery.c: the rest of recovery (JNL-22);
 * - journal_layout.c: what follows from the layout (JNL-29);
 * - cl_journal.c: the functions of cl_journal.h;
 * - journal_view.c: what is in the region, for a demonstration (journal_view.h).
 */
#ifndef CL_JOURNAL_INTERNAL_H
#define CL_JOURNAL_INTERNAL_H

#include "cl_journal.h"

#define CL_NO_SECTOR UINT32_MAX

/* Sequence numbers start at 1. */
#define CL_NO_TAG 0U

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		cl_journal_status status_ = (call);                                                                    \
		if (status_ != CL_JOURNAL_OK) {                                                                        \
			return status_;                                                                                \
		}                                                                                                      \
	} while (0)

typedef enum {
	/* The update isn't finished. During a replay: the transaction's commit hasn't been read yet. */
	CL_ENTRY_OPEN = 0,
	/* The update is finished, and its transaction is open. */
	CL_ENTRY_PENDING = 1,
	CL_ENTRY_COMMITTED = 2
} cl_entry_state;

/* A place in the log. */
typedef struct {
	/* The number of the log sector: 0 is the first after the base sectors. */
	uint32_t log_sector;
	uint32_t position;
} cl_log_place;

static inline bool cl_is_overwrite(const cl_journal *journal)
{
	return journal->flash.kind == CL_OVERWRITE_MEMORY;
}

static inline uint32_t cl_min(uint32_t first, uint32_t second)
{
	return first < second ? first : second;
}

static inline uint32_t cl_max(uint32_t first, uint32_t second)
{
	return first > second ? first : second;
}

/* The size rounded up to whole program units. */
static inline uint32_t cl_round_up(const cl_journal *journal, uint32_t size)
{
	uint32_t unit = journal->flash.program_unit;

	return (size + unit - 1) / unit * unit;
}

static inline uint32_t cl_address(const cl_journal *journal, uint32_t sector, uint32_t position)
{
	return sector * journal->flash.sector_size + position;
}

static inline uint32_t cl_log_address(const cl_journal *journal, cl_log_place place)
{
	return cl_address(journal, journal->base_count + place.log_sector, place.position);
}

/* A log sector in a set of them, which is a word with a bit for each. */
static inline uint32_t cl_log_bit(uint32_t log_sector)
{
	return 1U << log_sector;
}

/*
 * The layout (journal_layout.c).
 */

/* Sets everything that follows from the flash and the layout, or returns false if the journal can't work with them. */
bool cl_set_layout(cl_journal *journal, const cl_flash *flash, const cl_journal_layout *layout);

/*
 * The flash (journal_flash.c). After a call that fails, every later one fails too.
 */
cl_journal_status cl_flash_read(cl_journal *journal, uint32_t address, uint8_t *dst, uint32_t length);
cl_journal_status cl_flash_program(cl_journal *journal, uint32_t address, const uint8_t *src, uint32_t length);

/* Erases a sector, and notes that it's erased. A log sector then has no header and no records. Erase memory only. */
cl_journal_status cl_flash_erase(cl_journal *journal, uint32_t sector);

/* A write on overwrite memory that has to take: made once more if it doesn't read back, and then the memory is failing
 * (JNL-33). */
cl_journal_status cl_settle(cl_journal *journal, uint32_t address, const uint8_t *src, uint32_t length);

/* Overwrite memory: zeros over a base sector's confirmations and page header, or a log sector's header (JNL-32). */
cl_journal_status cl_retire(cl_journal *journal, uint32_t sector);

/* Whether the flash has these bytes at the address. */
cl_journal_status cl_flash_holds(cl_journal *journal, uint32_t address, const uint8_t *bytes, uint32_t length,
				 bool *holds);

/* Programs the bytes, and checks that they read back. */
cl_journal_status cl_flash_program_checked(cl_journal *journal, uint32_t address, const uint8_t *src, uint32_t length,
					   bool *holds);

/* Whether two ranges of the flash have the same bytes. */
cl_journal_status cl_flash_ranges_equal(cl_journal *journal, uint32_t first, uint32_t second, uint32_t length,
					bool *equal);

/* Whether the program unit at the address reads as erased. */
cl_journal_status cl_flash_is_blank(cl_journal *journal, uint32_t address, bool *is_blank);

/* Continues a CRC over a range of the flash. */
cl_journal_status cl_flash_crc(cl_journal *journal, uint32_t address, uint32_t length, uint32_t *crc);

/*
 * Headers and records as bytes (journal_record.c). Each encoder pads what it writes to whole program units with the
 * erase value, and returns the size with the padding.
 */

/* Sizes without the padding. */
#define CL_PAGE_HEADER_BYTES  32U
#define CL_LOG_HEADER_BYTES   16U
#define CL_CONFIRMATION_BYTES 4U
#define CL_SMALL_RECORD_BYTES 16U
#define CL_SEGMENT_HEADER     20U

/* A buffer for something of that size with its padding. */
#define CL_PADDED(bytes) ((bytes) + CL_JOURNAL_MAX_UNIT)

typedef struct {
	uint32_t page;
	uint32_t version;
	uint32_t applied;
	/* The CRC of the page's content. */
	uint32_t data_crc;
} cl_page_header;

typedef enum {
	CL_RECORD_SEGMENT = 0x5E,
	CL_RECORD_COMMIT = 0xC0,
	CL_RECORD_CANCEL = 0xCA,
	CL_RECORD_RETRY = 0xA9,
	CL_RECORD_SEAL = 0x5A,
	/* Ends a sector's log, where recovery settled it on overwrite memory (JNL-33). */
	CL_RECORD_STOP = 0xE0
} cl_record_type;

/* A record of the log, decoded. Which fields it has depends on its type. */
typedef struct {
	cl_record_type type;
	/* With the padding. 0 stands for the end of the sector's records. */
	uint32_t size;
	/* Of every type but a retry record: the sequence number of the commit. */
	uint32_t tag;
	/* Of a segment, and the update also of a cancel. */
	uint32_t update;
	uint32_t partition;
	uint32_t offset;
	uint32_t length;
	uint32_t crc;
	/* The segment is a commit of its own (JNL-12). */
	bool is_commit;
	/* Of a commit: how many segments it has, and the CRC of their CRCs. */
	uint32_t segment_count;
	uint32_t segments_crc;
	/* Of a retry record: the number of the log sector that the record behind it was first written to, and where. */
	uint32_t original_number;
	uint32_t original_position;
} cl_record;

/* CRC-32 as zlib computes it: 0 to start, or the CRC of the bytes before. */
uint32_t cl_crc32(uint32_t crc, const uint8_t *bytes, uint32_t length);
/* Continues a CRC over a word, as four bytes. */
uint32_t cl_crc32_word(uint32_t crc, uint32_t word);

uint32_t cl_encode_page_header(const cl_journal *journal, const cl_page_header *header, uint8_t *out);
/* Whether the bytes are a valid page header. The layout's identifier is an output, since it may be another's. */
bool cl_decode_page_header(const uint8_t *bytes, cl_page_header *header, uint32_t *layout_id);
/* The confirmation of the page header with these bytes. */
uint32_t cl_encode_confirmation(const cl_journal *journal, const uint8_t *page_header, uint8_t *out);

uint32_t cl_encode_log_header(const cl_journal *journal, uint32_t number, uint8_t *out);
bool cl_decode_log_header(const uint8_t *bytes, uint32_t *number, uint32_t *layout_id);
/* The CRC of a log header, which the records of its sector are tied to. */
uint32_t cl_log_header_crc(const uint8_t *bytes);

/* XORs an encoded record's CRC field with a log header's CRC: ties the record to that sector, or unties it (JNL-9). */
void cl_tie(uint8_t *record, uint32_t header_crc);

/* Encodes a segment, with its header and data. Sets its CRC in the record. */
uint32_t cl_encode_segment(const cl_journal *journal, cl_record *segment, const uint8_t *data, uint8_t *out);
uint32_t cl_encode_commit(const cl_journal *journal, uint32_t tag, uint32_t count, uint32_t segments_crc, uint8_t *out);
uint32_t cl_encode_cancel(const cl_journal *journal, uint32_t tag, uint32_t update, uint8_t *out);
uint32_t cl_encode_retry(const cl_journal *journal, uint32_t number, uint32_t position, uint8_t *out);
uint32_t cl_encode_seal(const cl_journal *journal, uint32_t tag, uint8_t *out);
uint32_t cl_encode_stop(const cl_journal *journal, uint8_t *out);

/* Reads the record at a place in the log. Its size is 0 if there is no valid record. Its CRC is its own, untied. */
cl_journal_status cl_read_record(cl_journal *journal, cl_log_place place, cl_record *record);

/*
 * The log (journal_log.c).
 */
typedef enum {
	CL_WRITE_OK,
	/* It didn't read back right. The sector is closed, because nothing may follow a record that may read wrong. */
	CL_WRITE_UNREADABLE,
	CL_WRITE_NO_SECTOR
} cl_write_result;

/* An encoded record, untied, and the tag that the sector it goes to must be kept for. Writing it ties it to its sector
 * for a moment, so the bytes aren't const. */
typedef struct {
	uint8_t *bytes;
	uint32_t size;
	uint32_t tag;
} cl_encoded;

void cl_log_add_tag(cl_journal *journal, uint32_t log_sector, uint32_t tag);
/* Forgets a sector's records, so that it's free. */
void cl_log_release(cl_journal *journal, uint32_t log_sector);
/* The set of log sectors that have live records: of what is open, or of commits that aren't in every page yet. */
uint32_t cl_log_sectors_in_use(const cl_journal *journal);
uint32_t cl_log_count_free(const cl_journal *journal);

/* Closes the current sector, and opens the next free one, if any. */
cl_journal_status cl_log_open_sector(cl_journal *journal, bool *is_open);

/* Writes a record once. The sector must have room for space_after bytes behind it, or a new one is opened. */
cl_journal_status cl_log_write(cl_journal *journal, const cl_encoded *record, uint32_t space_after,
			       cl_write_result *result, cl_log_place *place);

/* Writes a record, and if it doesn't read back, once more behind a retry record. */
cl_journal_status cl_log_append(cl_journal *journal, const cl_encoded *record, bool *is_written, cl_log_place *place);

/*
 * The index (journal_index.c).
 */

/* The first and the last page that an entry's range is in. */
void cl_index_pages(const cl_journal *journal, const cl_journal_entry *entry, uint32_t *first, uint32_t *last);
/* Whether every page that an entry is in has its change already. */
bool cl_index_is_applied(const cl_journal *journal, const cl_journal_entry *entry);

/* Adds an entry for a segment that was written at a place. The index must have room. */
void cl_index_add(cl_journal *journal, const cl_record *segment, cl_log_place place, cl_entry_state state);

/* What the transaction with a tag has in the index, as long as it isn't committed. Committed entries aren't touched. */
bool cl_index_has_uncommitted(const cl_journal *journal, uint32_t tag);
void cl_index_remove_uncommitted(cl_journal *journal, uint32_t tag);
/* Removes the segments of a transaction's update. */
void cl_index_remove_update(cl_journal *journal, uint32_t tag, uint32_t update);
/* Makes the entries of an update that is open pending. */
void cl_index_finish_update(cl_journal *journal, uint32_t tag, uint32_t update);
/* How many entries it has, and the CRC of their CRCs. */
void cl_index_summarize(const cl_journal *journal, uint32_t tag, uint32_t *count, uint32_t *crc);
/* Commits them, and removes the entries of earlier commits that they cover. */
void cl_index_commit(cl_journal *journal, uint32_t tag);
/* The segment of a commit of one segment is at another place now. */
void cl_index_move(cl_journal *journal, uint32_t tag, cl_log_place place);

/*
 * Checkpoints (journal_checkpoint.c).
 */

/* Moves every committed change into the pages, except those of kept_tag, which may be CL_NO_TAG. */
cl_journal_status cl_checkpoint(cl_journal *journal, uint32_t kept_tag);
/* Makes a new region: every partition reads as zeros, and the log is empty (JNL-6). */
cl_journal_status cl_format(cl_journal *journal);

/*
 * Recovery (journal_replay.c, journal_recovery.c).
 */

/* The last commit in the log: a commit record, or a segment that is a commit of its own. */
typedef struct {
	/* CL_NO_TAG if there is none. */
	uint32_t tag;
	bool is_segment;
	cl_log_place place;
	uint32_t size;
	/* The place of the original, if the record is a copy, or its own place. The sector is given by its number. */
	uint32_t original_number;
	uint32_t original_position;
	/* The record is a copy, and the original can still be read. */
	bool has_original;
	/* The set of log sectors that have copies of it. */
	uint32_t copies;
} cl_last_commit;

/* Reads the whole log, rebuilds the index, and finds the last commit. */
cl_journal_status cl_replay(cl_journal *journal, cl_last_commit *last);

/* Recovers the region, or formats it if it's new. */
cl_journal_status cl_recover(cl_journal *journal);

#endif
