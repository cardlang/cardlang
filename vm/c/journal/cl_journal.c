/*
 * cl_journal.c - the storage journal of vm/journal.md. A port of src/cardlang/journal/journal.py, rule by rule; the
 * comments name the rules. Recovery differs in one way: it reads the log in a single pass, keeping only the
 * transaction being gathered and each log sector's range of tags, so it needs no RAM for the whole log.
 */
#include "cl_journal.h"

#include <string.h>

enum { T_SEG = 0x5E, T_COMMIT = 0xC0, T_CANCEL = 0xCA, T_RETRY = 0xA9, T_SEAL = 0x5A };
enum { ST_OPEN = 0, ST_PENDING = 1, ST_COMMITTED = 2 };
#define NONE32 0xFFFFFFFFu
#define TRY(x) do { cl_journal_status s_ = (x); if (s_ != CL_JOURNAL_OK) return s_; } while (0)

/* ------------------------------------------------------------------ CRC-32 and little-endian fields */
uint32_t cl_journal_crc32(uint32_t crc, const uint8_t *data, uint32_t n) {
    crc = ~crc;
    for (uint32_t i = 0; i < n; i++) {
        crc ^= data[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return get16(p) | (get16(p + 2) << 16); }

/* ------------------------------------------------------------------ the flash; a stop ends everything */
static cl_journal_status rd(cl_journal *j, uint32_t addr, uint8_t *dst, uint32_t n) {
    if (j->dead) return CL_JOURNAL_FATAL;
    if (n && j->f.read(j->f.ctx, addr, dst, n)) { j->dead = true; return CL_JOURNAL_FATAL; }
    return CL_JOURNAL_OK;
}

static cl_journal_status prog(cl_journal *j, uint32_t addr, const uint8_t *src, uint32_t n) {
    if (j->dead) return CL_JOURNAL_FATAL;
    if (j->f.program(j->f.ctx, addr, src, n)) { j->dead = true; return CL_JOURNAL_FATAL; }
    return CL_JOURNAL_OK;
}

static uint32_t rup(const cl_journal *j, uint32_t n) { return (n + j->U - 1) / j->U * j->U; }
static uint32_t addr_of(const cl_journal *j, uint32_t sector, uint32_t off) { return sector * j->S + off; }
static bool is_log(const cl_journal *j, uint32_t sector) { return sector >= j->log_first; }

static void range_reset(cl_journal *j, uint32_t i) { j->lo[i] = NONE32; j->hi[i] = 0; }
static void range_add(cl_journal *j, uint32_t i, uint32_t tag) {
    if (j->lo[i] > j->hi[i]) { j->lo[i] = j->hi[i] = tag; return; }
    if (tag < j->lo[i]) j->lo[i] = tag;
    if (tag > j->hi[i]) j->hi[i] = tag;
}

static cl_journal_status erase(cl_journal *j, uint32_t sector) {
    if (j->dead) return CL_JOURNAL_FATAL;
    if (j->f.erase(j->f.ctx, sector)) { j->dead = true; return CL_JOURNAL_FATAL; }
    if (is_log(j, sector)) { range_reset(j, sector - j->log_first); j->lsn_valid[sector - j->log_first] = 0; }
    else j->erased_self[sector] = 1;
    return CL_JOURNAL_OK;
}

/* Whether n bytes at two places of the flash are equal. */
static cl_journal_status same(cl_journal *j, uint32_t a, uint32_t b, uint32_t n, bool *eq) {
    uint8_t x[32], y[32];
    *eq = true;
    for (uint32_t o = 0; o < n; o += 32) {
        uint32_t k = n - o < 32 ? n - o : 32;
        TRY(rd(j, a + o, x, k)); TRY(rd(j, b + o, y, k));
        if (memcmp(x, y, k) != 0) { *eq = false; return CL_JOURNAL_OK; }
    }
    return CL_JOURNAL_OK;
}

/* ------------------------------------------------------------------ formats (JNL-7 to JNL-9) */
static uint32_t pad(cl_journal *j, uint8_t *b, uint32_t n) {
    uint32_t m = rup(j, n);
    memset(b + n, j->E, m - n);
    return m;
}

static uint32_t log_header(cl_journal *j, uint8_t *b, uint32_t lsn) {
    memcpy(b, "CLJL", 4); put32(b + 4, j->id); put32(b + 8, lsn); put32(b + 12, cl_journal_crc32(0, b, 12));
    return pad(j, b, 16);
}

static uint32_t page_header(cl_journal *j, uint8_t *b, uint32_t page, uint32_t version, uint32_t applied, uint32_t dcrc,
                            uint32_t *hcrc) {
    memcpy(b, "CLJP", 4); put32(b + 4, j->id); put32(b + 8, page); put32(b + 12, version); put32(b + 16, applied);
    put32(b + 20, dcrc); put32(b + 24, NONE32);
    *hcrc = cl_journal_crc32(0, b, 28);
    put32(b + 28, *hcrc);
    return pad(j, b, 32);
}

static uint32_t small_rec(cl_journal *j, uint8_t *b, uint8_t type, uint32_t a, uint32_t x, uint32_t y) {
    b[0] = type; b[1] = 0xFF; put16(b + 2, a); put32(b + 4, x); put32(b + 8, y); put32(b + 12, cl_journal_crc32(0, b, 12));
    return pad(j, b, 16);
}

static uint32_t segment(cl_journal *j, uint8_t *b, uint32_t flags, uint32_t part, uint32_t tag, uint32_t off,
                        const uint8_t *data, uint32_t n, uint32_t upd, uint32_t *crc) {
    b[0] = T_SEG; b[1] = (uint8_t)flags; put16(b + 2, part); put32(b + 4, tag); put32(b + 8, off); put16(b + 12, n);
    put16(b + 14, upd);
    memmove(b + 20, data, n);
    *crc = cl_journal_crc32(cl_journal_crc32(0, b, 16), b + 20, n);
    put32(b + 16, *crc);
    return pad(j, b, 20 + n);
}

/* ------------------------------------------------------------------ pages and liveness (JNL-8, JNL-17) */
static void pages_of(const cl_journal *j, uint32_t part, uint32_t off, uint32_t n, uint32_t *first, uint32_t *last) {
    uint32_t a = j->part_base[part] + off;
    *first = a / j->page_size;
    *last = (a + (n ? n : 1) - 1) / j->page_size;
}

static bool applied_everywhere(const cl_journal *j, const cl_journal_entry *e) {
    uint32_t p0, p1;
    pages_of(j, e->part, e->off, e->n, &p0, &p1);
    for (uint32_t p = p0; p <= p1; p++) if (j->pages[p].applied < e->tag) return false;
    return true;
}

static uint32_t live_tags(const cl_journal *j, uint32_t *live) {
    uint32_t n = 0;
    if (j->has_exclude) live[n++] = j->exclude;
    if (j->txn_open) live[n++] = j->txn_tag;
    if (j->upd_open) live[n++] = j->upd_tag;
    for (uint32_t i = 0; i < j->n_index; i++) {
        const cl_journal_entry *e = &j->index[i];
        if (e->state != ST_COMMITTED || !applied_everywhere(j, e)) live[n++] = e->tag;
    }
    return n;
}

static bool is_free(const cl_journal *j, uint32_t i, const uint32_t *live, uint32_t n) {
    if ((int32_t)i == j->cur) return false;
    if (j->lo[i] > j->hi[i]) return true;
    for (uint32_t k = 0; k < n; k++) if (live[k] >= j->lo[i] && live[k] <= j->hi[i]) return false;
    return true;
}

static uint32_t free_count(const cl_journal *j) {
    uint32_t live[CL_JOURNAL_MAX_INDEX + 3], n = live_tags(j, live), c = 0;
    for (uint32_t i = 0; i < j->lay.log_sectors; i++) if (is_free(j, i, live, n)) c++;
    return c;
}

/* ------------------------------------------------------------------ appending (JNL-10) */
static cl_journal_status open_sector(cl_journal *j, bool *ok) {
    uint32_t L = j->lay.log_sectors;
    int32_t old = j->cur;
    uint32_t start = (uint32_t)(old >= 0 ? old : j->last_opened);
    uint32_t live[CL_JOURNAL_MAX_INDEX + 3], n;
    j->cur = -1;
    n = live_tags(j, live);
    *ok = false;
    for (uint32_t k = 1; k <= 2 * L; k++) {                /* a second pass tries again a sector whose header failed */
        uint32_t i = (start + k) % L;
        if ((int32_t)i == old || !is_free(j, i, live, n)) continue;
        TRY(erase(j, j->log_first + i));
        uint32_t lsn = j->next_lsn++;
        uint8_t h[CL_JOURNAL_MAX_UNIT + 16], back[CL_JOURNAL_MAX_UNIT + 16];
        uint32_t m = log_header(j, h, lsn);
        TRY(prog(j, addr_of(j, j->log_first + i, 0), h, m));
        TRY(rd(j, addr_of(j, j->log_first + i, 0), back, m));
        if (memcmp(h, back, m) != 0) continue;           /* dirty, its number used up */
        j->lsn[i] = lsn; j->lsn_valid[i] = 1;
        j->cur = (int32_t)i; j->pos = j->log_hdr; j->last_opened = (int32_t)i;
        *ok = true;
        return CL_JOURNAL_OK;
    }
    return CL_JOURNAL_OK;
}

/* Program one record at the end of the current sector. *res: 0 read back right, 1 didn't (the sector is closed),
 * 2 no free sector. */
static cl_journal_status write_rec(cl_journal *j, const uint8_t *rec, uint32_t n, uint32_t tag, uint32_t room, int *res,
                                   uint32_t *sector, uint32_t *off) {
    if (j->cur < 0 || j->pos + n + room > j->S) {
        bool ok;
        TRY(open_sector(j, &ok));
        if (!ok) { *res = 2; return CL_JOURNAL_OK; }
    }
    uint32_t i = (uint32_t)j->cur;
    *sector = j->log_first + i; *off = j->pos;
    j->pos += n;
    range_add(j, i, tag);
    TRY(prog(j, addr_of(j, *sector, *off), rec, n));
    TRY(rd(j, addr_of(j, *sector, *off), j->tmp, n));
    if (memcmp(rec, j->tmp, n) == 0) { *res = 0; return CL_JOURNAL_OK; }
    j->cur = -1;                                         /* closed: nothing may follow a record that may read wrong */
    *res = 1;
    return CL_JOURNAL_OK;
}

/* Write a record, and again behind a retry record if it doesn't read back. *ok false: the flash is failing. */
static cl_journal_status append(cl_journal *j, const uint8_t *rec, uint32_t n, uint32_t tag, bool *ok, uint32_t *sector,
                                uint32_t *off) {
    int res;
    *ok = false;
    TRY(write_rec(j, rec, n, tag, 0, &res, sector, off));
    if (res == 0) { *ok = true; return CL_JOURNAL_OK; }
    if (res == 2) return CL_JOURNAL_OK;
    uint8_t retry[CL_JOURNAL_MAX_UNIT + 16];
    uint32_t m = small_rec(j, retry, T_RETRY, *off, j->lsn[*sector - j->log_first], NONE32);
    uint32_t s2, o2;
    TRY(write_rec(j, retry, m, tag, n, &res, &s2, &o2));
    if (res != 0) return CL_JOURNAL_OK;
    TRY(write_rec(j, rec, n, tag, 0, &res, sector, off));
    *ok = res == 0;
    return CL_JOURNAL_OK;
}

/* ------------------------------------------------------------------ the index (JNL-17) */
static void index_remove_if(cl_journal *j, uint32_t tag, int state, int upd) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < j->n_index; i++) {
        cl_journal_entry *e = &j->index[i];
        bool drop = e->tag == tag && (state < 0 || e->state == state) && (upd < 0 || e->upd == (uint32_t)upd);
        if (!drop) j->index[k++] = *e;
    }
    j->n_index = k;
}

/* Entries of earlier commits lying wholly inside one segment of commit `tag`. */
static void drop_covered(cl_journal *j, uint32_t tag) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < j->n_index; i++) {
        cl_journal_entry *e = &j->index[i];
        bool covered = false;
        if (e->state == ST_COMMITTED && e->tag != tag)
            for (uint32_t q = 0; q < j->n_index && !covered; q++) {
                const cl_journal_entry *c = &j->index[q];
                covered = c->tag == tag && c->state == ST_COMMITTED && c->part == e->part && c->off <= e->off
                          && e->off + e->n <= c->off + c->n;
            }
        if (!covered) j->index[k++] = *e;
    }
    j->n_index = k;
}

/* ------------------------------------------------------------------ checkpoints (JNL-19) */
static uint32_t next_spare(const cl_journal *j) {
    for (uint32_t k = 1; k <= j->base_count; k++) {
        uint32_t s = (j->last_written + k) % j->base_count;
        if (j->spare[s]) return s;
    }
    return NONE32;
}

/* A chunk of page p's new content: its copy in `src` (or zeros), with the entries folded laid over it. */
static cl_journal_status page_chunk(cl_journal *j, uint32_t p, int32_t src, uint32_t applied, const bool *folded,
                                    uint32_t o, uint32_t n, uint8_t *out) {
    if (src < 0) memset(out, 0, n);
    else TRY(rd(j, addr_of(j, (uint32_t)src, j->page_hdr + o), out, n));
    if (!folded) return CL_JOURNAL_OK;
    uint32_t lo = p * j->page_size + o, hi = lo + n;
    for (uint32_t i = 0; i < j->n_index; i++) {
        const cl_journal_entry *e = &j->index[i];
        if (!folded[i] || e->tag <= applied) continue;
        uint32_t a = j->part_base[e->part] + e->off, b = a + e->n;
        uint32_t x = a > lo ? a : lo, y = b < hi ? b : hi;
        if (x < y) TRY(rd(j, e->addr + (x - a), out + (x - lo), y - x));
    }
    return CL_JOURNAL_OK;
}

/* Write page p into base sector s, check it, then confirm it twice (JNL-7). *ok false if anything reads back wrong. */
static cl_journal_status program_page(cl_journal *j, uint32_t s, uint32_t p, uint32_t version, uint32_t applied,
                                      int32_t src, uint32_t src_applied, const bool *folded, bool *ok) {
    uint32_t ch = j->U > 32 ? j->U : 32 / j->U * j->U, dcrc = 0;
    uint8_t back[64];
    *ok = false;
    for (uint32_t o = 0; o < j->page_size; o += ch) {
        uint32_t n = j->page_size - o < ch ? j->page_size - o : ch;
        TRY(page_chunk(j, p, src, src_applied, folded, o, n, j->chunk));
        dcrc = cl_journal_crc32(dcrc, j->chunk, n);
        TRY(prog(j, addr_of(j, s, j->page_hdr + o), j->chunk, n));
    }
    uint8_t h[CL_JOURNAL_MAX_UNIT + 32], hb[CL_JOURNAL_MAX_UNIT + 32];
    uint32_t hc, hn = page_header(j, h, p, version, applied, dcrc, &hc);
    TRY(prog(j, addr_of(j, s, 0), h, hn));
    for (uint32_t o = 0; o < j->page_size; o += ch) {
        uint32_t n = j->page_size - o < ch ? j->page_size - o : ch;
        TRY(page_chunk(j, p, src, src_applied, folded, o, n, j->chunk));
        TRY(rd(j, addr_of(j, s, j->page_hdr + o), back, n));
        if (memcmp(back, j->chunk, n) != 0) return CL_JOURNAL_OK;
    }
    TRY(rd(j, addr_of(j, s, 0), hb, hn));
    if (memcmp(h, hb, hn) != 0) return CL_JOURNAL_OK;
    uint8_t c[CL_JOURNAL_MAX_UNIT + 4], cb[CL_JOURNAL_MAX_UNIT + 4];
    put32(c, hc);
    uint32_t cn = pad(j, c, 4);
    for (uint32_t at = j->S - 2 * j->conf; at < j->S; at += j->conf) {     /* the first confirmation, then the second */
        TRY(prog(j, addr_of(j, s, at), c, cn));
        TRY(rd(j, addr_of(j, s, at), cb, cn));
        if (memcmp(c, cb, cn) != 0) return CL_JOURNAL_OK;
    }
    *ok = true;
    return CL_JOURNAL_OK;
}

static cl_journal_status checkpoint(cl_journal *j, bool exclude, uint32_t ex) {
    bool folded[CL_JOURNAL_MAX_INDEX];
    uint32_t S = 0, any = 0;
    for (uint32_t i = 0; i < j->n_index; i++) {
        const cl_journal_entry *e = &j->index[i];
        folded[i] = e->state == ST_COMMITTED && !(exclude && e->tag == ex);
        if (folded[i]) { any++; if (e->tag > S) S = e->tag; }
    }
    if (!any) return CL_JOURNAL_OK;
    for (uint32_t p = 0; p < j->P; p++) {
        bool needed = false;
        for (uint32_t i = 0; i < j->n_index && !needed; i++) {
            uint32_t p0, p1;
            if (!folded[i] || j->index[i].tag <= j->pages[p].applied) continue;
            pages_of(j, j->index[i].part, j->index[i].off, j->index[i].n, &p0, &p1);
            needed = p0 <= p && p <= p1;
        }
        if (!needed) continue;
        cl_journal_page old = j->pages[p];
        bool ok = false;
        uint32_t s = 0;
        for (int attempt = 0; attempt < 2 && !ok; attempt++) {
            s = next_spare(j);
            if (s == NONE32) return CL_JOURNAL_FATAL;
            if (!j->erased_self[s]) TRY(erase(j, s));
            j->erased_self[s] = 0;
            TRY(program_page(j, s, p, old.version + 1, S, (int32_t)old.sector, old.applied, folded, &ok));
            if (!ok) { TRY(erase(j, s)); j->last_written = s; }   /* a failed copy is erased before the next try */
        }
        if (!ok) return CL_JOURNAL_FATAL;
        j->pages[p].sector = s; j->pages[p].version = old.version + 1; j->pages[p].applied = S;
        j->spare[s] = 0; j->last_written = s;
        TRY(erase(j, old.sector));
        j->spare[old.sector] = 1;
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i < j->n_index; i++) if (!folded[i]) j->index[k++] = j->index[i];
    j->n_index = k;
    return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_checkpoint(cl_journal *j) {
    if (j->txn_open || j->upd_open) return CL_JOURNAL_FATAL;
    return checkpoint(j, false, 0);
}

cl_journal_status cl_journal_idle(cl_journal *j) {
    if (j->txn_open || j->upd_open) return CL_JOURNAL_OK;
    if (2 * free_count(j) < j->lay.log_sectors - 1 || 2 * j->n_index > j->lay.index_entries) return checkpoint(j, false, 0);
    return CL_JOURNAL_OK;
}

/* ------------------------------------------------------------------ room (JNL-14) */
static cl_journal_status room(cl_journal *j) {
    if (free_count(j) >= j->reserve && j->lay.index_entries - j->n_index >= j->lay.allowance) return CL_JOURNAL_OK;
    TRY(checkpoint(j, false, 0));
    if (free_count(j) >= j->reserve && j->lay.index_entries - j->n_index >= j->lay.allowance) return CL_JOURNAL_OK;
    return CL_JOURNAL_FATAL;
}

/* ------------------------------------------------------------------ updates and transactions (JNL-11 to JNL-13) */
uint32_t cl_journal_atomic_capacity(const cl_journal *j) { return j->atomic; }

cl_journal_status cl_journal_update_begin(cl_journal *j, uint32_t part, uint32_t off, uint32_t n) {
    if (j->dead || j->upd_open || part >= j->lay.part_count || off + n > j->lay.part_sizes[part]) return CL_JOURNAL_FATAL;
    if (n > j->atomic) return CL_JOURNAL_TXN_CAPACITY;
    if (!j->txn_open) {
        TRY(room(j));
        j->upd_tag = j->next_seq++; j->upd_num = 0;
    } else {
        j->upd_tag = j->txn_tag; j->upd_num = j->txn_upd++;
    }
    j->upd_open = true; j->upd_alone = !j->txn_open; j->upd_part = part; j->upd_off = off; j->upd_n = n;
    j->buf_len = 0; j->upd_bytes = j->upd_segs = j->upd_flushed = 0; j->upd_failed = j->upd_selfc = false;
    return CL_JOURNAL_OK;
}

static cl_journal_status commit_tag(cl_journal *j, uint32_t tag, uint8_t from) {
    uint32_t count = 0, rcrc = 0;
    for (uint32_t i = 0; i < j->n_index; i++) {
        cl_journal_entry *e = &j->index[i];
        if (e->tag != tag || e->state != from) continue;
        uint8_t c[4];
        put32(c, e->crc);
        rcrc = cl_journal_crc32(rcrc, c, 4);
        count++;
    }
    uint32_t m = small_rec(j, j->rec, T_COMMIT, count, tag, rcrc), s, o;
    bool ok;
    TRY(append(j, j->rec, m, tag, &ok, &s, &o));
    if (!ok) return CL_JOURNAL_FATAL;
    for (uint32_t i = 0; i < j->n_index; i++)
        if (j->index[i].tag == tag && j->index[i].state == from) j->index[i].state = ST_COMMITTED;
    drop_covered(j, tag);
    return CL_JOURNAL_OK;
}

static cl_journal_status flush(cl_journal *j, bool final) {
    if (!j->buf_len) return CL_JOURNAL_OK;
    uint32_t n = j->buf_len, start = j->buf_start;
    j->buf_len = 0;
    bool *failed = j->txn_open ? &j->txn_failed : &j->upd_failed;
    if (*failed) return CL_JOURNAL_OK;                   /* a failed transaction writes nothing more (JNL-10) */
    bool self = j->upd_alone && final && j->upd_flushed == 0;
    uint32_t c, m = segment(j, j->rec, self ? 1u : 0u, j->upd_part, j->upd_tag, start, j->buf, n, j->upd_num, &c);
    uint32_t *bytes = j->txn_open ? &j->txn_bytes : &j->upd_bytes, *segs = j->txn_open ? &j->txn_segs : &j->upd_segs;
    *bytes += m; (*segs)++;
    if (*bytes > j->T || *segs > j->lay.allowance || j->n_index >= j->lay.index_entries) return CL_JOURNAL_TXN_CAPACITY;
    bool ok;
    uint32_t s, o;
    TRY(append(j, j->rec, m, j->upd_tag, &ok, &s, &o));
    if (!ok) {
        if (self) return CL_JOURNAL_FATAL;
        *failed = true;
        return CL_JOURNAL_OK;
    }
    cl_journal_entry *e = &j->index[j->n_index++];
    e->part = j->upd_part; e->off = start; e->n = n; e->addr = addr_of(j, s, o + 20); e->tag = j->upd_tag;
    e->upd = (uint16_t)j->upd_num; e->crc = c; e->state = ST_OPEN;
    j->upd_flushed++;
    if (self) { e->state = ST_COMMITTED; j->upd_selfc = true; drop_covered(j, j->upd_tag); }
    return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_update_write(cl_journal *j, uint32_t off, const uint8_t *src, uint32_t n) {
    if (j->dead || !j->upd_open || off < j->upd_off || off + n > j->upd_off + j->upd_n) return CL_JOURNAL_FATAL;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = off + i;
        if (j->buf_len && (p != j->buf_start + j->buf_len || j->buf_len == j->lay.staging)) TRY(flush(j, false));
        if (!j->buf_len) j->buf_start = p;
        j->buf[j->buf_len++] = src[i];
    }
    return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_update_abort(cl_journal *j) {
    if (!j->upd_open) return CL_JOURNAL_OK;
    index_remove_if(j, j->upd_tag, ST_OPEN, j->upd_alone ? -1 : (int)j->upd_num);
    j->upd_open = false;
    if (j->txn_open && j->upd_flushed && !j->txn_failed) {
        uint32_t m = small_rec(j, j->rec, T_CANCEL, j->upd_num, j->upd_tag, NONE32), s, o;
        bool ok;
        TRY(append(j, j->rec, m, j->upd_tag, &ok, &s, &o));
        if (!ok) j->txn_failed = true;
    }
    return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_update_end(cl_journal *j) {
    if (j->dead || !j->upd_open) return CL_JOURNAL_FATAL;
    cl_journal_status st = flush(j, true);
    if (st != CL_JOURNAL_OK) {
        if (st != CL_JOURNAL_FATAL) TRY(cl_journal_update_abort(j));
        return st;
    }
    j->upd_open = false;
    if (!j->upd_alone) {
        for (uint32_t i = 0; i < j->n_index; i++)
            if (j->index[i].tag == j->upd_tag && j->index[i].upd == j->upd_num && j->index[i].state == ST_OPEN)
                j->index[i].state = ST_PENDING;
        return CL_JOURNAL_OK;
    }
    if (j->upd_failed) { index_remove_if(j, j->upd_tag, ST_OPEN, -1); return CL_JOURNAL_COMMIT_FAILED; }
    if (!j->upd_flushed || j->upd_selfc) return CL_JOURNAL_OK;
    return commit_tag(j, j->upd_tag, ST_OPEN);
}

cl_journal_status cl_journal_txn_begin(cl_journal *j) {
    if (j->dead || j->txn_open || j->upd_open) return CL_JOURNAL_FATAL;
    TRY(room(j));
    j->txn_open = true; j->txn_tag = j->next_seq++; j->txn_upd = 0; j->txn_bytes = j->txn_segs = 0; j->txn_failed = false;
    return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_txn_commit(cl_journal *j) {
    if (j->dead || !j->txn_open || j->upd_open) return CL_JOURNAL_FATAL;
    j->txn_open = false;
    if (j->txn_failed) { index_remove_if(j, j->txn_tag, -1, -1); return CL_JOURNAL_COMMIT_FAILED; }
    bool any = false;
    for (uint32_t i = 0; i < j->n_index && !any; i++) any = j->index[i].tag == j->txn_tag;
    if (!any) return CL_JOURNAL_OK;
    return commit_tag(j, j->txn_tag, ST_PENDING);
}

cl_journal_status cl_journal_txn_abort(cl_journal *j) {
    if (!j->txn_open) return CL_JOURNAL_OK;
    if (j->upd_open) TRY(cl_journal_update_abort(j));
    index_remove_if(j, j->txn_tag, -1, -1);
    j->txn_open = false;
    return CL_JOURNAL_OK;
}

/* ------------------------------------------------------------------ reading (JNL-18) */
cl_journal_status cl_journal_read(cl_journal *j, uint32_t part, uint32_t off, uint8_t *dst, uint32_t n) {
    if (j->dead || part >= j->lay.part_count || off + n > j->lay.part_sizes[part]) return CL_JOURNAL_FATAL;
    for (uint32_t i = 0; i < n;) {                       /* the pages, a page at a time */
        uint32_t la = j->part_base[part] + off + i, p = la / j->page_size, po = la % j->page_size;
        uint32_t k = n - i < j->page_size - po ? n - i : j->page_size - po;
        TRY(rd(j, addr_of(j, j->pages[p].sector, j->page_hdr + po), dst + i, k));
        i += k;
    }
    for (uint32_t x = 0; x < j->n_index; x++) {         /* then the segments, in log order */
        const cl_journal_entry *e = &j->index[x];
        if (e->state == ST_OPEN || e->part != part) continue;
        uint32_t lo = off > e->off ? off : e->off, hi = off + n < e->off + e->n ? off + n : e->off + e->n;
        for (uint32_t q = lo; q < hi;) {
            uint32_t la = j->part_base[part] + q, p = la / j->page_size, po = la % j->page_size;
            uint32_t k = hi - q < j->page_size - po ? hi - q : j->page_size - po;
            if (!(e->state == ST_COMMITTED && e->tag <= j->pages[p].applied))
                TRY(rd(j, e->addr + q - e->off, dst + q - off, k));
            q += k;
        }
    }
    return CL_JOURNAL_OK;
}

/* ------------------------------------------------------------------ the layout (JNL-28, JNL-29) */
static bool derive(cl_journal *j) {
    const cl_journal_layout *l = &j->lay;
    j->S = j->f.sector_size; j->U = j->f.program_unit; j->E = j->f.erase_value;
    if (!j->U || j->U > CL_JOURNAL_MAX_UNIT || j->S % j->U || j->S > 65536u || l->part_count == 0
        || l->part_count > CL_JOURNAL_MAX_PARTS || l->log_sectors < 4 || l->log_sectors > CL_JOURNAL_MAX_LOG
        || l->spares < 1 || l->staging < 1 || l->staging > CL_JOURNAL_MAX_STAGING || l->index_entries > CL_JOURNAL_MAX_INDEX
        || l->allowance > l->index_entries || l->allowance > CL_JOURNAL_MAX_ALLOWANCE || l->allowance > 65535u)
        return false;
    j->page_hdr = rup(j, 32); j->log_hdr = rup(j, 16); j->conf = rup(j, 4);
    if (j->S <= j->page_hdr + 2 * j->conf) return false;
    j->page_size = j->S - j->page_hdr - 2 * j->conf;
    uint32_t total = 0;
    for (uint32_t i = 0; i < l->part_count; i++) { j->part_base[i] = total; total += l->part_sizes[i]; }
    j->P = total ? (total + j->page_size - 1) / j->page_size : 1;
    j->base_count = j->P + l->spares; j->log_first = j->base_count; j->sectors = j->base_count + l->log_sectors;
    if (j->P > CL_JOURNAL_MAX_PAGES || j->base_count > CL_JOURNAL_MAX_BASE || j->sectors != j->f.sector_count) return false;
    j->R = rup(j, 20 + l->staging);
    j->log_payload = j->S - j->log_hdr;
    if (j->log_payload < j->R + rup(j, 16)) return false;
    j->u = j->log_payload - j->R;
    uint32_t max_t = (l->log_sectors - 3) * j->u;
    j->T = l->capacity ? l->capacity : max_t;
    if (j->T == 0 || j->T > max_t) return false;
    j->reserve = (j->T + j->u - 1) / j->u + 1;
    j->atomic = 0;
    for (uint32_t segs = 1; segs <= l->allowance; segs++) {
        uint32_t size = segs * rup(j, 20 + l->staging) + (segs > 1 ? rup(j, 16) : 0);
        if (size <= j->T) j->atomic = segs * l->staging;
    }
    uint8_t b[28 + 4 * CL_JOURNAL_MAX_PARTS];
    put32(b, j->S); put32(b + 4, j->U); put32(b + 8, j->E); put32(b + 12, l->log_sectors); put32(b + 16, l->spares);
    put32(b + 20, l->staging); put32(b + 24, l->part_count);
    for (uint32_t i = 0; i < l->part_count; i++) put32(b + 28 + 4 * i, l->part_sizes[i]);
    j->id = cl_journal_crc32(0, b, 28 + 4 * l->part_count);
    return true;
}

/* ------------------------------------------------------------------ formatting (JNL-6) */
static cl_journal_status format(cl_journal *j) {
    for (uint32_t s = 0; s < j->sectors; s++) TRY(erase(j, s));
    for (uint32_t s = 0; s < j->base_count; s++) { j->spare[s] = s >= j->P; j->erased_self[s] = s >= j->P; }
    for (uint32_t p = 0; p < j->P; p++) {
        bool ok;
        TRY(program_page(j, p, p, 1, 0, -1, 0, NULL, &ok));
        if (!ok) { TRY(erase(j, p)); TRY(program_page(j, p, p, 1, 0, -1, 0, NULL, &ok)); }
        if (!ok) return CL_JOURNAL_FATAL;
        j->pages[p].sector = p; j->pages[p].version = 1; j->pages[p].applied = 0;
    }
    j->last_written = j->P - 1;
    j->n_index = 0; j->cur = -1; j->last_opened = (int32_t)j->lay.log_sectors - 1; j->next_lsn = 1; j->next_seq = 1;
    bool ok;
    TRY(open_sector(j, &ok));
    return ok ? CL_JOURNAL_OK : CL_JOURNAL_FATAL;
}

/* ------------------------------------------------------------------ recovery (JNL-22) */
typedef struct { uint32_t lsn, at, addr, crc, part, off, n, upd; bool cancelled; } acc_seg;

typedef struct {
    bool has, is_seg, is_copy, orig_valid;
    uint32_t tag, sector, at, size, end, orig_lsn, orig_at;
} closing_rec;

/* A record of log sector `sector` at `off`, or *size 0 at the end of the sector's valid records. */
static cl_journal_status parse(cl_journal *j, uint32_t sector, uint32_t off, uint8_t *h, uint32_t *size) {
    uint8_t unit[CL_JOURNAL_MAX_UNIT];
    *size = 0;
    if (off + j->U > j->S) return CL_JOURNAL_OK;
    TRY(rd(j, addr_of(j, sector, off), unit, j->U));
    bool erased = true;
    for (uint32_t i = 0; i < j->U; i++) erased = erased && unit[i] == j->E;
    if (erased) return CL_JOURNAL_OK;
    if (off + 16 > j->S) return CL_JOURNAL_OK;
    TRY(rd(j, addr_of(j, sector, off), h, 16));
    if (h[0] == T_SEG) {
        if (off + 20 > j->S) return CL_JOURNAL_OK;
        TRY(rd(j, addr_of(j, sector, off), h, 20));
        uint32_t n = get16(h + 12), m = rup(j, 20 + n);
        if (n > j->lay.staging || off + m > j->S || get16(h + 2) >= j->lay.part_count) return CL_JOURNAL_OK;
        uint32_t c = cl_journal_crc32(0, h, 16);
        uint8_t d[32];
        for (uint32_t o = 0; o < n; o += 32) {
            uint32_t k = n - o < 32 ? n - o : 32;
            TRY(rd(j, addr_of(j, sector, off + 20 + o), d, k));
            c = cl_journal_crc32(c, d, k);
        }
        if (c != get32(h + 16)) return CL_JOURNAL_OK;
        *size = m;
    } else if (h[0] == T_COMMIT || h[0] == T_CANCEL || h[0] == T_RETRY || h[0] == T_SEAL) {
        if (off + rup(j, 16) > j->S || cl_journal_crc32(0, h, 12) != get32(h + 12)) return CL_JOURNAL_OK;
        *size = rup(j, 16);
    }
    return CL_JOURNAL_OK;
}

static int32_t sector_of_lsn(const cl_journal *j, uint32_t lsn) {
    for (uint32_t i = 0; i < j->lay.log_sectors; i++) if (j->lsn_valid[i] && j->lsn[i] == lsn) return (int32_t)i;
    return -1;
}

/* A valid commit: its segments go into the index, unless already applied everywhere (JNL-22 step 4). */
static cl_journal_status emit(cl_journal *j, uint32_t tag, const acc_seg *segs, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (segs[i].cancelled) continue;
        cl_journal_entry e;
        e.part = segs[i].part; e.off = segs[i].off; e.n = segs[i].n; e.addr = segs[i].addr; e.tag = tag;
        e.crc = segs[i].crc; e.upd = (uint16_t)segs[i].upd; e.state = ST_COMMITTED;
        if (applied_everywhere(j, &e)) continue;
        if (j->n_index >= CL_JOURNAL_MAX_INDEX || j->n_index >= j->lay.index_entries) return CL_JOURNAL_FATAL;
        j->index[j->n_index++] = e;
    }
    drop_covered(j, tag);
    return CL_JOURNAL_OK;
}

static cl_journal_status recover(cl_journal *j) {
    uint32_t L = j->lay.log_sectors;
    /* step 1: every header */
    bool any_valid = false, page_ok[CL_JOURNAL_MAX_BASE], first[CL_JOURNAL_MAX_BASE], second[CL_JOURNAL_MAX_BASE];
    uint32_t page_no[CL_JOURNAL_MAX_BASE], ver[CL_JOURNAL_MAX_BASE], app[CL_JOURNAL_MAX_BASE];
    for (uint32_t s = 0; s < j->sectors; s++) {
        uint8_t h[32];
        if (s < j->base_count) page_ok[s] = first[s] = second[s] = false;
        else j->lsn_valid[s - j->log_first] = 0;
        TRY(rd(j, addr_of(j, s, 0), h, 32));
        if (memcmp(h, "CLJP", 4) == 0 && cl_journal_crc32(0, h, 28) == get32(h + 28)) {
            if (get32(h + 4) != j->id) return CL_JOURNAL_FATAL;          /* another layout (JNL-24) */
            any_valid = true;
            if (s >= j->base_count || get32(h + 8) >= j->P) continue;
            page_ok[s] = true; page_no[s] = get32(h + 8); ver[s] = get32(h + 12); app[s] = get32(h + 16);
            uint32_t dcrc = 0, ch = 32;
            uint8_t d[32], c[CL_JOURNAL_MAX_UNIT + 4], want[CL_JOURNAL_MAX_UNIT + 4];
            for (uint32_t o = 0; o < j->page_size; o += ch) {
                uint32_t k = j->page_size - o < ch ? j->page_size - o : ch;
                TRY(rd(j, addr_of(j, s, j->page_hdr + o), d, k));
                dcrc = cl_journal_crc32(dcrc, d, k);
            }
            if (dcrc != get32(h + 20)) continue;
            put32(want, get32(h + 28));
            pad(j, want, 4);
            TRY(rd(j, addr_of(j, s, j->S - 2 * j->conf), c, j->conf));
            first[s] = memcmp(c, want, j->conf) == 0;
            TRY(rd(j, addr_of(j, s, j->S - j->conf), c, j->conf));
            second[s] = first[s] && memcmp(c, want, j->conf) == 0;
        } else if (memcmp(h, "CLJL", 4) == 0 && cl_journal_crc32(0, h, 12) == get32(h + 12)) {
            if (get32(h + 4) != j->id) return CL_JOURNAL_FATAL;
            any_valid = true;
            if (s >= j->log_first) { j->lsn[s - j->log_first] = get32(h + 8); j->lsn_valid[s - j->log_first] = 1; }
        }
    }
    /* step 2: what the region is */
    bool any_log = false, as_formatted = true;
    for (uint32_t i = 0; i < L; i++) any_log = any_log || j->lsn_valid[i];
    for (uint32_t s = 0; s < j->base_count; s++) if (page_ok[s] && (ver[s] != 1 || app[s] != 0)) as_formatted = false;
    if (!any_valid) return format(j);
    if (!any_log) return as_formatted ? format(j) : CL_JOURNAL_FATAL;
    /* step 3: each page; other confirmed copies are erased before the log is touched */
    for (uint32_t s = 0; s < j->base_count; s++) { j->spare[s] = 1; j->erased_self[s] = 0; }
    for (uint32_t p = 0; p < j->P; p++) {
        int32_t best = -1;
        bool use_second = false;
        for (uint32_t s = 0; s < j->base_count; s++) use_second = use_second || (page_ok[s] && page_no[s] == p && second[s]);
        for (uint32_t s = 0; s < j->base_count; s++) {
            if (!page_ok[s] || page_no[s] != p || !(use_second ? second[s] : first[s])) continue;
            if (best >= 0 && ver[s] == ver[best]) return CL_JOURNAL_FATAL;
            if (best < 0 || ver[s] > ver[best]) best = (int32_t)s;
        }
        if (best < 0) return CL_JOURNAL_FATAL;
        j->pages[p].sector = (uint32_t)best; j->pages[p].version = ver[best]; j->pages[p].applied = app[best];
        j->spare[best] = 0;
    }
    for (uint32_t s = 0; s < j->base_count; s++)
        if (j->spare[s] && page_ok[s] && first[s]) TRY(erase(j, s));
    {
        uint32_t best_p = 0;
        for (uint32_t p = 1; p < j->P; p++) if (j->pages[p].applied >= j->pages[best_p].applied) best_p = p;
        j->last_written = j->pages[best_p].sector;
    }
    /* step 4: the log, in one pass */
    uint32_t order[CL_JOURNAL_MAX_LOG], n_order = 0, max_tag = 0;
    for (uint32_t i = 0; i < L; i++) {
        range_reset(j, i);
        if (!j->lsn_valid[i]) continue;
        uint32_t k = n_order++;
        while (k > 0 && j->lsn[order[k - 1]] > j->lsn[i]) { order[k] = order[k - 1]; k--; }
        order[k] = i;
    }
    j->next_lsn = j->lsn[order[n_order - 1]] + 1;
    j->last_opened = (int32_t)order[n_order - 1];
    j->n_index = 0;
    acc_seg acc[CL_JOURNAL_MAX_ALLOWANCE];
    uint32_t acc_n = 0, acc_tag = 0;
    bool acc_has = false, retry = false;
    uint32_t r_lsn = 0, r_at = 0, r_sector = 0, r_end = 0;
    closing_rec last = { false, false, false, false, 0, 0, 0, 0, 0, 0, 0 };
    bool copy_sec[CL_JOURNAL_MAX_LOG] = { false };      /* sectors holding copies of the last commit */
    for (uint32_t oi = 0; oi < n_order; oi++) {
        uint32_t i = order[oi], sector = j->log_first + i, off = j->log_hdr, size;
        uint8_t h[20];
        for (;;) {
            TRY(parse(j, sector, off, h, &size));
            if (!size) break;
            bool is_copy = retry && r_sector == sector && r_end == off;
            uint32_t named_lsn = r_lsn, named_at = r_at;
            retry = false;
            uint32_t type = h[0], tag = type == T_RETRY ? 0 : get32(h + 4);
            if (type == T_RETRY) {
                retry = true; r_at = get16(h + 2); r_lsn = get32(h + 4); r_sector = sector; r_end = off + size;
                off += size;
                continue;
            }
            range_add(j, i, tag);
            if (tag > max_tag) max_tag = tag;
            /* a copy's original: valid and equal, it counts once, as the copy (JNL-22 step 4) */
            bool orig_valid = false;
            int32_t osec = is_copy ? sector_of_lsn(j, named_lsn) : -1;
            if (osec >= 0) {
                TRY(same(j, addr_of(j, j->log_first + (uint32_t)osec, named_at), addr_of(j, sector, off), size, &orig_valid));
                if (orig_valid) range_add(j, (uint32_t)osec, tag);
            }
            if (type == T_SEG && !(h[1] & 1)) {
                bool replaced = false;
                for (uint32_t k = 0; k < acc_n && is_copy && orig_valid && acc_has && acc_tag == tag; k++)
                    if (acc[k].lsn == named_lsn && acc[k].at == named_at) {
                        acc[k].lsn = j->lsn[i]; acc[k].at = off; acc[k].addr = addr_of(j, sector, off + 20);
                        replaced = true;
                        break;
                    }
                if (!replaced) {
                    if (!acc_has || acc_tag != tag) { acc_has = true; acc_tag = tag; acc_n = 0; }
                    if (acc_n < CL_JOURNAL_MAX_ALLOWANCE) {
                        acc_seg *a = &acc[acc_n++];
                        a->lsn = j->lsn[i]; a->at = off; a->addr = addr_of(j, sector, off + 20); a->crc = get32(h + 16);
                        a->part = get16(h + 2); a->off = get32(h + 8); a->n = get16(h + 12); a->upd = get16(h + 14);
                        a->cancelled = false;
                    }
                }
            } else if (type == T_CANCEL) {
                for (uint32_t k = 0; acc_has && acc_tag == tag && k < acc_n; k++)
                    if (acc[k].upd == get16(h + 2)) acc[k].cancelled = true;
            } else if (type == T_SEG || type == T_COMMIT) {
                bool closes = false;
                if (is_copy && last.has && last.tag == tag) {
                    /* a copy of the last commit, made by a start: it takes the commit's place */
                    if (type == T_SEG)
                        for (uint32_t k = 0; k < j->n_index; k++)
                            if (j->index[k].tag == tag) j->index[k].addr = addr_of(j, sector, off + 20);
                    closes = true;
                } else if (type == T_SEG) {
                    acc_seg one;
                    one.lsn = j->lsn[i]; one.at = off; one.addr = addr_of(j, sector, off + 20); one.crc = get32(h + 16);
                    one.part = get16(h + 2); one.off = get32(h + 8); one.n = get16(h + 12); one.upd = 0;
                    one.cancelled = false;
                    TRY(emit(j, tag, &one, 1));
                    closes = true;
                } else if (acc_has && acc_tag == tag) {
                    uint32_t count = 0, rcrc = 0;
                    for (uint32_t k = 0; k < acc_n; k++) {
                        if (acc[k].cancelled) continue;
                        uint8_t c[4];
                        put32(c, acc[k].crc);
                        rcrc = cl_journal_crc32(rcrc, c, 4);
                        count++;
                    }
                    if (count == get16(h + 2) && rcrc == get32(h + 8)) {
                        TRY(emit(j, tag, acc, acc_n));
                        acc_has = false;
                        closes = true;
                    }
                }
                if (closes) {
                    if (!(last.has && last.tag == tag)) memset(copy_sec, 0, sizeof copy_sec);
                    if (is_copy) copy_sec[i] = true;
                    last.has = true; last.is_seg = type == T_SEG; last.tag = tag; last.sector = sector; last.at = off;
                    last.size = size; last.end = off + size; last.is_copy = is_copy; last.orig_valid = is_copy && orig_valid;
                    last.orig_lsn = is_copy ? named_lsn : j->lsn[i]; last.orig_at = is_copy ? named_at : off;
                }
            }
            off += size;
        }
        retry = false;
    }
    for (uint32_t p = 0; p < j->P; p++) if (j->pages[p].applied > max_tag) max_tag = j->pages[p].applied;
    j->next_seq = max_tag + 1;
    j->cur = -1;
    /* step 5: make the last commit safe */
    if (last.has) {
        bool follows = false;
        if (last.end + j->U <= j->S) {
            uint8_t unit[CL_JOURNAL_MAX_UNIT];
            TRY(rd(j, addr_of(j, last.sector, last.end), unit, j->U));
            for (uint32_t k = 0; k < j->U; k++) follows = follows || unit[k] != j->E;
        }
        if (!follows) {
            TRY(rd(j, addr_of(j, last.sector, last.at), j->rec, last.size));
            if (last.is_copy && last.orig_valid)       /* the original still holds the change: release copies' sectors */
                for (uint32_t i = 0; i < L; i++)
                    if (copy_sec[i] && j->lo[i] == last.tag && j->hi[i] == last.tag) range_reset(j, i);
            if (free_count(j) == 0) TRY(checkpoint(j, true, last.tag));
            uint8_t r[CL_JOURNAL_MAX_UNIT + 16], seal[CL_JOURNAL_MAX_UNIT + 16];
            uint32_t rn = small_rec(j, r, T_RETRY, last.orig_at, last.orig_lsn, NONE32);
            uint32_t sn = small_rec(j, seal, T_SEAL, 0xFFFF, last.tag, NONE32);
            for (uint32_t attempt = 0; attempt <= L; attempt++) {
                bool ok;
                int res;
                uint32_t s1 = 0, o1 = 0, s2 = 0, o2 = 0, s3 = 0, o3 = 0;
                TRY(open_sector(j, &ok));
                if (!ok) return CL_JOURNAL_FATAL;
                uint32_t fresh = (uint32_t)j->cur;
                TRY(write_rec(j, r, rn, last.tag, last.size, &res, &s1, &o1));
                if (res == 0) TRY(write_rec(j, j->rec, last.size, last.tag, rup(j, 16), &res, &s2, &o2));
                if (res != 0) { range_reset(j, fresh); continue; }   /* only this attempt is there */
                TRY(write_rec(j, seal, sn, last.tag, 0, &res, &s3, &o3));   /* proves the copy complete */
                if (last.is_seg)
                    for (uint32_t k = 0; k < j->n_index; k++)
                        if (j->index[k].tag == last.tag) j->index[k].addr = addr_of(j, s2, o2 + 20);
                return CL_JOURNAL_OK;
            }
            return CL_JOURNAL_FATAL;
        }
    }
    /* step 6: a fresh sector */
    bool ok;
    TRY(open_sector(j, &ok));
    if (!ok) {
        TRY(checkpoint(j, false, 0));
        TRY(open_sector(j, &ok));
        if (!ok) return CL_JOURNAL_FATAL;
    }
    return CL_JOURNAL_OK;
}

cl_journal_status cl_journal_open(cl_journal *j, const cl_flash *flash, const cl_journal_layout *layout) {
    memset(j, 0, sizeof *j);
    j->f = *flash;
    j->lay = *layout;
    j->cur = -1;
    if (!derive(j)) return CL_JOURNAL_FATAL;
    for (uint32_t i = 0; i < j->lay.log_sectors; i++) range_reset(j, i);
    return recover(j);
}
