/*
 * cl_journal.h - the storage journal of vm/journal.md: atomic updates, transactions and recovery on raw NOR flash.
 *
 * A port of the working model in src/cardlang/journal/journal.py, which tests/journal_check.py checks against a power
 * cut at every flash operation. C11, no heap, no global state: every table has a fixed maximum, below, and a build
 * describes its flash and partitions in a cl_journal_layout (JNL-28).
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
#define CL_JOURNAL_MAX_PARTS 16u
#endif
#ifndef CL_JOURNAL_MAX_PAGES
#define CL_JOURNAL_MAX_PAGES 32u
#endif
#ifndef CL_JOURNAL_MAX_BASE
#define CL_JOURNAL_MAX_BASE 40u          /* pages and spares */
#endif
#ifndef CL_JOURNAL_MAX_LOG
#define CL_JOURNAL_MAX_LOG 16u
#endif
#ifndef CL_JOURNAL_MAX_INDEX
#define CL_JOURNAL_MAX_INDEX 128u
#endif
#ifndef CL_JOURNAL_MAX_ALLOWANCE
#define CL_JOURNAL_MAX_ALLOWANCE 64u
#endif
#ifndef CL_JOURNAL_MAX_STAGING
#define CL_JOURNAL_MAX_STAGING 512u
#endif
#ifndef CL_JOURNAL_MAX_UNIT
#define CL_JOURNAL_MAX_UNIT 64u
#endif

/* The flash (JNL-1). Each call returns 0, or anything else if the device stopped, such as on a power cut: the
 * journal then stops too, and reports CL_JOURNAL_FATAL. */
typedef struct {
    uint32_t sector_size, sector_count, program_unit;
    uint8_t erase_value;
    int (*read)(void *ctx, uint32_t addr, uint8_t *dst, uint32_t n);
    int (*program)(void *ctx, uint32_t addr, const uint8_t *src, uint32_t n);
    int (*erase)(void *ctx, uint32_t sector);
    void *ctx;
} cl_flash;

/* What a build chooses (JNL-28). capacity 0 means the largest allowed, (L - 3) x u. */
typedef struct {
    uint32_t part_count;
    uint32_t part_sizes[CL_JOURNAL_MAX_PARTS];
    uint32_t log_sectors, spares, staging, index_entries, allowance, capacity;
} cl_journal_layout;

typedef enum {
    CL_JOURNAL_OK = 0,
    CL_JOURNAL_TXN_CAPACITY,             /* over T, A or the atomic capacity (JNL-14) */
    CL_JOURNAL_COMMIT_FAILED,            /* the flash failed before the commit; rolled back (JNL-16) */
    CL_JOURNAL_FATAL                     /* CL_FATAL: stop (JNL-10, JNL-19, JNL-22, JNL-24), or the flash stopped */
} cl_journal_status;

typedef struct { uint32_t part, off, n, addr, tag, crc; uint16_t upd; uint8_t state; } cl_journal_entry;
typedef struct { uint32_t sector, version, applied; } cl_journal_page;

typedef struct cl_journal {
    cl_flash f;
    cl_journal_layout lay;
    /* what follows from the layout (JNL-29) */
    uint32_t S, U, page_hdr, log_hdr, conf, page_size, P, base_count, log_first, sectors, R, log_payload, u, T,
             reserve, atomic, id, part_base[CL_JOURNAL_MAX_PARTS];
    uint8_t E;
    /* the page table (JNL-17) */
    cl_journal_page pages[CL_JOURNAL_MAX_PAGES];
    uint8_t spare[CL_JOURNAL_MAX_BASE], erased_self[CL_JOURNAL_MAX_BASE];
    uint32_t last_written;
    /* the log: each sector's number, and the range of tags of its records (JNL-8) */
    uint32_t lsn[CL_JOURNAL_MAX_LOG], lo[CL_JOURNAL_MAX_LOG], hi[CL_JOURNAL_MAX_LOG];
    uint8_t lsn_valid[CL_JOURNAL_MAX_LOG];
    int32_t cur, last_opened;            /* log sector indexes, or -1 */
    uint32_t pos, next_lsn, next_seq;
    /* the index (JNL-17) */
    cl_journal_entry index[CL_JOURNAL_MAX_INDEX];
    uint32_t n_index;
    /* the open transaction and update (JNL-11 to JNL-13) */
    bool txn_open, txn_failed, upd_open, upd_alone, upd_failed, upd_selfc;
    uint32_t txn_tag, txn_upd, txn_bytes, txn_segs;
    uint32_t upd_part, upd_off, upd_n, upd_tag, upd_num, upd_bytes, upd_segs, upd_flushed, buf_len, buf_start;
    uint8_t buf[CL_JOURNAL_MAX_STAGING];
    bool has_exclude;
    uint32_t exclude;
    bool dead;                           /* the flash stopped */
    uint8_t rec[CL_JOURNAL_MAX_STAGING + 64], tmp[CL_JOURNAL_MAX_STAGING + 64], chunk[64];
} cl_journal;

/* Recover the journal (JNL-22), or format a new region (JNL-6). */
cl_journal_status cl_journal_open(cl_journal *j, const cl_flash *flash, const cl_journal_layout *layout);
cl_journal_status cl_journal_read(cl_journal *j, uint32_t part, uint32_t off, uint8_t *dst, uint32_t n);
cl_journal_status cl_journal_update_begin(cl_journal *j, uint32_t part, uint32_t off, uint32_t n);
cl_journal_status cl_journal_update_write(cl_journal *j, uint32_t off, const uint8_t *src, uint32_t n);
cl_journal_status cl_journal_update_end(cl_journal *j);
cl_journal_status cl_journal_update_abort(cl_journal *j);
cl_journal_status cl_journal_txn_begin(cl_journal *j);
cl_journal_status cl_journal_txn_commit(cl_journal *j);
cl_journal_status cl_journal_txn_abort(cl_journal *j);
cl_journal_status cl_journal_checkpoint(cl_journal *j);
cl_journal_status cl_journal_idle(cl_journal *j);        /* a checkpoint, if one is due */

/* The atomic capacity (JNL-14), for cl_hal_atomic_capacity. */
uint32_t cl_journal_atomic_capacity(const cl_journal *j);

/* CRC-32 as zlib computes it (JNL-7): crc = cl_journal_crc32(0, data, n), or continued from an earlier value. */
uint32_t cl_journal_crc32(uint32_t crc, const uint8_t *data, uint32_t n);

#ifdef __cplusplus
}
#endif
#endif
