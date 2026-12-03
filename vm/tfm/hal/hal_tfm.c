/*
 * hal_tfm.c - the HAL of the CARDLANG partition on TF-M (hal_tfm.h).
 *
 * It follows the host HAL (vm/c/hal-host/hal_host.c) wherever the two can agree, so that vm/c/test/hal_check.c gives
 * the same report on both. Every function computes its result into the HAL's own memory first, and checks the
 * output's capacity last (HAL-8, HAL-10, HAL-13).
 */
#include <string.h>
#include "hal_tfm.h"
#include "psa/client.h"
#include "psa_manifest/sid.h"
#include "cardlang_tfm.h"

#define ECDSA PSA_ALG_DETERMINISTIC_ECDSA(PSA_ALG_SHA_256)
#define HMAC PSA_ALG_HMAC(PSA_ALG_SHA_256)
#define TRY(x) do { cl_status s_ = (x); if (s_ != CL_OK) return s_; } while (0)
#define MAP_SIZE (CL_TFM_PKEYS * CL_TFM_MAP_ENTRY)
#define META_SIZE (MAP_SIZE + CL_TFM_RECORD)     /* the second journal partition: the key map, then the install record */

static uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void put32le(uint8_t *b, uint32_t v) {
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}

static uint32_t get32le(const uint8_t *b) {
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

/* ------------------------------------------------------------------ the flash, through CARDLANG_FLASH */

static int fl_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t n) {
    uint8_t req[8];
    (void)ctx;
    put32le(req, addr); put32le(req + 4, n);
    psa_invec in[1] = {{req, sizeof req}};
    psa_outvec out[1] = {{dst, n}};
    return psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_READ, in, 1, out, 1) == PSA_SUCCESS ? 0 : 1;
}

/* A commit program is a commit record or a self-committing segment (JNL-9): the test hook cuts the power there,
 * before any of it reaches the flash, as the host HAL does. */
static int fl_program(void *ctx, uint32_t addr, const uint8_t *src, uint32_t n) {
    cl_tfm_store *st = (cl_tfm_store *)ctx;
    uint8_t req[4];
    bool commit = n >= 2 && (src[0] == 0xC0 || (src[0] == 0x5E && (src[1] & 1u)));
    if (commit && st->cut_at != 0 && --st->cut_at == 0) { st->down = true; return 1; }
    put32le(req, addr);
    psa_invec in[2] = {{req, sizeof req}, {src, n}};
    return psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_PROGRAM, in, 2, NULL, 0) == PSA_SUCCESS ? 0 : 1;
}

static int fl_erase(void *ctx, uint32_t sector) {
    uint8_t req[4];
    (void)ctx;
    put32le(req, sector);
    psa_invec in[1] = {{req, sizeof req}};
    return psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_ERASE, in, 1, NULL, 0) == PSA_SUCCESS ? 0 : 1;
}

static cl_status region_info(cl_tfm_store *st, uint32_t *sector, uint32_t *unit) {
    uint8_t b[12];
    psa_outvec out[1] = {{b, sizeof b}};
    if (psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_INFO, NULL, 0, out, 1) != PSA_SUCCESS) return CL_FATAL;
    *sector = get32le(b); st->region_sectors = get32le(b + 4); *unit = get32le(b + 8);
    return CL_OK;
}

/* ------------------------------------------------------------------ the store */

static cl_status jst(cl_tfm_store *st, cl_journal_status s) {
    switch (s) {
    case CL_JOURNAL_OK: return CL_OK;
    case CL_JOURNAL_TXN_CAPACITY: return CL_TXN_CAPACITY;
    case CL_JOURNAL_COMMIT_FAILED: return CL_COMMIT_FAILED;
    default: st->down = true; return CL_FATAL;
    }
}

cl_status cl_tfm_store_erase(cl_tfm_store *st) {
    uint32_t sector, unit;
    TRY(region_info(st, &sector, &unit));
    for (uint32_t s = 0; s < st->region_sectors; s++) if (fl_erase(st, s) != 0) return CL_FATAL;
    return CL_OK;
}

/* The journal's geometry: 8-byte program units, 8 log sectors and one spare, a 256-byte staging buffer, as the host
 * HAL's (JNL-29). The journal takes the first sectors of the region it needs. */
cl_status cl_tfm_store_open(cl_tfm_store *st, const uint32_t *sizes, uint32_t apps) {
    uint32_t sector, unit, total = 0;
    memset(st, 0, sizeof *st);
    if (apps == 0 || apps > CL_TFM_APPS || 2u * apps > CL_JOURNAL_MAX_PARTS) return CL_FATAL;
    TRY(region_info(st, &sector, &unit));
    if (unit == 0 || 8u % unit != 0) return CL_FATAL;
    st->apps = apps;
    st->layout.part_count = 2u * apps;
    for (uint32_t a = 0; a < apps; a++) {
        st->layout.part_sizes[2u * a] = sizes[a] ? sizes[a] : 1u;
        st->layout.part_sizes[2u * a + 1u] = META_SIZE;
        total += st->layout.part_sizes[2u * a] + META_SIZE;
    }
    st->layout.log_sectors = 8; st->layout.spares = 1; st->layout.staging = 256;
    st->layout.index_entries = 128; st->layout.allowance = 64; st->layout.capacity = 0;
    uint32_t page = sector - 32u - 16u;          /* a page header and two confirmations, in 8-byte units */
    st->flash.sector_size = sector; st->flash.program_unit = 8; st->flash.erase_value = 0xFF;
    st->flash.sector_count = (total + page - 1u) / page + st->layout.spares + st->layout.log_sectors;
    if (st->flash.sector_count > st->region_sectors) return CL_FATAL;
    st->flash.read = fl_read; st->flash.program = fl_program; st->flash.erase = fl_erase; st->flash.ctx = st;
    st->generation = 1;
    return jst(st, cl_journal_open(&st->journal, &st->flash, &st->layout));
}

void cl_tfm_hal_wipe(cl_hal *hal) {
    memset(hal->in, 0, sizeof hal->in); memset(hal->chunk, 0, sizeof hal->chunk); memset(hal->out, 0, sizeof hal->out);
}

void cl_tfm_store_restart(cl_tfm_store *st) { st->down = true; }

/* ------------------------------------------------------------------ the key map (JNL-26) */

static psa_key_id_t backend_id(const cl_hal *hal, uint32_t slot) {
    return (psa_key_id_t)(CL_TFM_KEY_BASE + hal->app * CL_TFM_SLOTS + slot);
}

/* Destroy every backend key of the application that the committed key map doesn't name. */
static void sweep(cl_hal *hal) {
    for (uint32_t s = 0; s < CL_TFM_SLOTS; s++) if (!hal->committed[s]) (void)psa_destroy_key(backend_id(hal, s));
}

/* The key map as committed: the persistent keys, the committed slots, then the sweep. */
static cl_status load_map(cl_hal *hal) {
    uint8_t b[MAP_SIZE];
    TRY(jst(hal->store, cl_journal_read(&hal->store->journal, 2u * hal->app + 1u, 0, b, MAP_SIZE)));
    memset(hal->pkeys, 0, sizeof hal->pkeys);
    memset(hal->committed, 0, sizeof hal->committed);
    for (uint32_t i = 0; i < CL_TFM_PKEYS; i++) {
        const uint8_t *e = b + i * CL_TFM_MAP_ENTRY;
        if (e[6] != 1 || e[4] >= CL_TFM_SLOTS) continue;
        cl_tfm_key *k = &hal->pkeys[i];
        k->used = true; k->id = get32le(e); k->slot = e[4]; k->type = e[5]; k->storage = CL_STORAGE_PERSISTENT;
        k->psa = backend_id(hal, k->slot); k->serial = ++hal->serial;
        hal->committed[k->slot] = true;
    }
    sweep(hal);
    return CL_OK;
}

/* Persistent key entry i into the key map: one update, which joins the open transaction or commits on its own. */
static cl_status save_entry(cl_hal *hal, uint32_t i) {
    cl_tfm_store *st = hal->store;
    const cl_tfm_key *k = &hal->pkeys[i];
    uint8_t e[CL_TFM_MAP_ENTRY] = {0};
    uint32_t part = 2u * hal->app + 1u, off = i * CL_TFM_MAP_ENTRY;
    if (k->used) { put32le(e, k->id); e[4] = k->slot; e[5] = k->type; e[6] = 1; }
    cl_status s = jst(st, cl_journal_update_begin(&st->journal, part, off, CL_TFM_MAP_ENTRY));
    if (s == CL_OK) s = jst(st, cl_journal_update_write(&st->journal, off, e, CL_TFM_MAP_ENTRY));
    if (s == CL_OK) return jst(st, cl_journal_update_end(&st->journal));
    if (!st->down) (void)cl_journal_update_abort(&st->journal);
    return s;
}

static void drop_volatile(cl_hal *hal) {
    for (uint32_t i = 0; i < CL_TFM_VKEYS; i++) {
        if (hal->vkeys[i].used) (void)psa_destroy_key(hal->vkeys[i].psa);
        memset(&hal->vkeys[i], 0, sizeof hal->vkeys[i]);
    }
}

cl_status cl_tfm_hal_init(cl_hal *hal, cl_tfm_store *st, uint32_t app) {
    memset(hal, 0, sizeof *hal);
    if (app >= st->apps) return CL_FATAL;
    hal->store = st; hal->app = app; hal->size = st->layout.part_sizes[2u * app]; hal->generation = st->generation;
#ifdef CL_TFM_TEST_HOOKS
    static const char seed[] = "cardlang-test-drbg";            /* the Python VM's default seed */
    memcpy(hal->seed, seed, sizeof seed - 1); hal->seed_len = (uint32_t)(sizeof seed - 1);
#endif
    return load_map(hal);
}

/* After a power cut the device starts again: the journal recovers, and what was in RAM is gone (HAL-6, VEX-43). */
static cl_status up(cl_hal *hal) {
    cl_tfm_store *st = hal->store;
    if (st->down) {
        st->down = false;
        TRY(jst(st, cl_journal_open(&st->journal, &st->flash, &st->layout)));
        st->generation++;
    }
    if (hal->generation == st->generation) return CL_OK;
    hal->generation = st->generation;
    hal->in_txn = false; hal->update.open = false;
    drop_volatile(hal);
    return load_map(hal);
}

cl_status cl_tfm_hal_clear(cl_hal *hal) {
    cl_tfm_store *st = hal->store;
    uint32_t data = 2u * hal->app, step = min32(CL_TFM_CHUNK, cl_journal_atomic_capacity(&st->journal));
    TRY(up(hal));
    if (hal->in_txn || hal->update.open || step == 0) return CL_FATAL;
    memset(hal->chunk, 0, sizeof hal->chunk);
    TRY(jst(st, cl_journal_update_begin(&st->journal, data + 1u, 0, META_SIZE)));     /* first: not installed, no keys */
    TRY(jst(st, cl_journal_update_write(&st->journal, 0, hal->chunk, META_SIZE)));
    TRY(jst(st, cl_journal_update_end(&st->journal)));
    for (uint32_t off = 0; off < hal->size; off += step) {
        uint32_t k = min32(hal->size - off, step);
        TRY(jst(st, cl_journal_update_begin(&st->journal, data, off, k)));
        TRY(jst(st, cl_journal_update_write(&st->journal, off, hal->chunk, k)));
        TRY(jst(st, cl_journal_update_end(&st->journal)));
    }
    drop_volatile(hal);
    return load_map(hal);                                       /* no keys: the sweep destroys them all */
}

/* ------------------------------------------------------------------ the install record */

cl_status cl_tfm_install_read(cl_hal *hal, bool *installed, uint8_t identity[CL_TFM_IDENTITY]) {
    uint8_t b[CL_TFM_RECORD];
    TRY(up(hal));
    TRY(jst(hal->store, cl_journal_read(&hal->store->journal, 2u * hal->app + 1u, MAP_SIZE, b, sizeof b)));
    if (b[0] > 1) return CL_FATAL;
    *installed = b[0] == 1;
    memcpy(identity, b + 8, CL_TFM_IDENTITY);
    return CL_OK;
}

cl_status cl_tfm_install_write(cl_hal *hal, const uint8_t identity[CL_TFM_IDENTITY]) {
    cl_tfm_store *st = hal->store;
    uint8_t b[CL_TFM_RECORD] = {1};
    TRY(up(hal));
    if (hal->in_txn || hal->update.open) return CL_FATAL;
    memcpy(b + 8, identity, CL_TFM_IDENTITY);
    TRY(jst(st, cl_journal_update_begin(&st->journal, 2u * hal->app + 1u, MAP_SIZE, sizeof b)));
    TRY(jst(st, cl_journal_update_write(&st->journal, MAP_SIZE, b, sizeof b)));
    return jst(st, cl_journal_update_end(&st->journal));
}

/* ------------------------------------------------------------------ storage (HAL-15 to HAL-20) */

uint32_t cl_hal_storage_size(cl_hal *hal) { return hal->size; }
uint32_t cl_hal_atomic_capacity(cl_hal *hal) { return cl_journal_atomic_capacity(&hal->store->journal); }

cl_status cl_hal_read(cl_hal *hal, uint32_t off, uint8_t *dst, uint32_t n) {
    TRY(up(hal));
    if (off > hal->size || n > hal->size - off) return CL_FATAL;
    return jst(hal->store, cl_journal_read(&hal->store->journal, 2u * hal->app, off, dst, n));
}

cl_status cl_hal_update_begin(cl_hal *hal, uint32_t off, uint32_t len) {
    TRY(up(hal));
    if (hal->update.open || off > hal->size || len > hal->size - off) return CL_FATAL;
    if (len > cl_hal_atomic_capacity(hal)) return CL_TXN_CAPACITY;
    TRY(jst(hal->store, cl_journal_update_begin(&hal->store->journal, 2u * hal->app, off, len)));
    hal->update.open = true; hal->update.off = off; hal->update.len = len;
    return CL_OK;
}

cl_status cl_hal_update_write(cl_hal *hal, uint32_t off, const uint8_t *src, uint32_t n) {
    if (!hal->update.open || off < hal->update.off || n > hal->update.len - (off - hal->update.off)) return CL_FATAL;
    return jst(hal->store, cl_journal_update_write(&hal->store->journal, off, src, n));
}

cl_status cl_hal_update_end(cl_hal *hal) {
    if (!hal->update.open) return CL_FATAL;
    hal->update.open = false;
    return jst(hal->store, cl_journal_update_end(&hal->store->journal));
}

cl_status cl_hal_update_abort(cl_hal *hal) {
    if (hal->update.open && !hal->store->down) (void)cl_journal_update_abort(&hal->store->journal);
    hal->update.open = false;
    return CL_OK;
}

/* The source is read in chunks while the update is open: an open update is invisible to reads (HAL-20), so the
 * chunks are the whole source as it was (HAL-18). */
cl_status cl_hal_copy(cl_hal *hal, uint32_t dst_off, uint32_t src_off, uint32_t n) {
    TRY(up(hal));
    if (src_off > hal->size || n > hal->size - src_off) return CL_FATAL;
    TRY(cl_hal_update_begin(hal, dst_off, n));
    for (uint32_t done = 0; done < n; ) {
        uint32_t k = min32(n - done, CL_TFM_CHUNK);
        cl_status s = jst(hal->store, cl_journal_read(&hal->store->journal, 2u * hal->app, src_off + done, hal->chunk, k));
        if (s == CL_OK) s = jst(hal->store, cl_journal_update_write(&hal->store->journal, dst_off + done, hal->chunk, k));
        if (s != CL_OK) { (void)cl_hal_update_abort(hal); return s; }
        done += k;
    }
    return cl_hal_update_end(hal);
}

/* Persistent key changes join the transaction (HAL-19, BP-24); the key map rolls back with the data. */
cl_status cl_hal_txn_begin(cl_hal *hal) {
    if (hal->in_txn) return CL_FATAL;
    TRY(up(hal));
    TRY(jst(hal->store, cl_journal_txn_begin(&hal->store->journal)));
    hal->in_txn = true;
    return CL_OK;
}

cl_status cl_hal_txn_abort(cl_hal *hal) {
    bool was = hal->in_txn;
    hal->in_txn = false;
    if (!was || hal->store->down) return CL_OK;
    TRY(jst(hal->store, cl_journal_txn_abort(&hal->store->journal)));
    return load_map(hal);
}

cl_status cl_hal_txn_commit(cl_hal *hal) {
    if (!hal->in_txn) return CL_FATAL;
    hal->in_txn = false;
    cl_status s = jst(hal->store, cl_journal_txn_commit(&hal->store->journal));
    if (s == CL_COMMIT_FAILED) TRY(load_map(hal));             /* rolled back */
    if (s != CL_OK) return s;
    memset(hal->committed, 0, sizeof hal->committed);          /* the key map as it is now is committed */
    for (uint32_t i = 0; i < CL_TFM_PKEYS; i++)
        if (hal->pkeys[i].used) { hal->committed[hal->pkeys[i].slot] = true; hal->pkeys[i].fresh = false; }
    sweep(hal);
    return CL_OK;
}

/* ------------------------------------------------------------------ descriptors */

/* A small input whole: its pointer, or read from persistent storage into the HAL's memory (HAL-11). */
static const uint8_t *whole(cl_hal *hal, const cl_in *in, unsigned slot, cl_status *s) {
    *s = CL_OK;
    if (in->ptr != NULL) return in->ptr;
    if (in->len > sizeof hal->in[slot]) { *s = CL_ERR_CAPACITY; return NULL; }
    if (in->len) *s = in->read(in, 0, hal->in[slot], in->len);
    return hal->in[slot];
}

#define IN(var, desc, slot) \
    cl_status s_##var; const uint8_t *var = whole(hal, (desc), (slot), &s_##var); \
    if (s_##var != CL_OK) return s_##var

/* The bytes [from, from + len) of an input, a chunk at a time, to fn. */
typedef psa_status_t (*sink)(void *op, const uint8_t *b, size_t n);

static cl_status feed(cl_hal *hal, const cl_in *in, uint32_t from, uint32_t len, sink fn, void *op) {
    for (uint32_t done = 0; done < len; ) {
        uint32_t k = min32(len - done, CL_TFM_CHUNK);
        const uint8_t *p = hal->chunk;
        if (in->ptr != NULL) p = in->ptr + from + done;
        else TRY(in->read(in, from + done, hal->chunk, k));
        if (fn(op, p, k) != PSA_SUCCESS) return CL_FATAL;
        done += k;
    }
    return CL_OK;
}

static psa_status_t hash_sink(void *op, const uint8_t *b, size_t n) { return psa_hash_update((psa_hash_operation_t *)op, b, n); }
static psa_status_t mac_sink(void *op, const uint8_t *b, size_t n) { return psa_mac_update((psa_mac_operation_t *)op, b, n); }
static psa_status_t ad_sink(void *op, const uint8_t *b, size_t n) { return psa_aead_update_ad((psa_aead_operation_t *)op, b, n); }

/* Write a computed result: capacity last (HAL-10). */
static cl_status put_out(const cl_out *out, const uint8_t *src, uint32_t n, uint32_t *written) {
    if (n > out->cap) return CL_ERR_CAPACITY;
    if (out->ptr != NULL) memmove(out->ptr, src, n);
    else if (n) TRY(out->write(out, 0, src, n));
    if (written) *written = n;
    return CL_OK;
}

/* SHA-256 of an input. */
static cl_status hash_of(cl_hal *hal, const cl_in *in, uint8_t *h) {
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    size_t n = 0;
    if (psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS) return CL_FATAL;
    cl_status s = feed(hal, in, 0, in->len, hash_sink, &op);
    if (s == CL_OK && (psa_hash_finish(&op, h, 32, &n) != PSA_SUCCESS || n != 32)) s = CL_FATAL;
    (void)psa_hash_abort(&op);
    return s;
}

/* ------------------------------------------------------------------ the generator */

#ifdef CL_TFM_TEST_HOOKS
/* The host HAL's: SHA-256(seed || counter), the counter big-endian on 8 bytes (HAL-31). */
static cl_status drbg(cl_hal *hal, uint8_t *dst, uint32_t n) {
    uint8_t block[72], h[32];
    memcpy(block, hal->seed, hal->seed_len);
    for (uint32_t done = 0; done < n; ) {
        uint64_t c = hal->counter++;
        size_t len = 0;
        for (int i = 0; i < 8; i++) block[hal->seed_len + (uint32_t)i] = (uint8_t)(c >> (56 - 8 * i));
        if (psa_hash_compute(PSA_ALG_SHA_256, block, hal->seed_len + 8u, h, sizeof h, &len) != PSA_SUCCESS) return CL_FATAL;
        uint32_t k = min32(n - done, 32u);
        memcpy(dst + done, h, k); done += k;
    }
    memset(h, 0, sizeof h);
    return CL_OK;
}

/* d = 1 + (x mod (n - 1)) for a 40-byte big-endian x, as the host HAL and the Python VM generate a P-256 scalar. */
static const uint8_t P256_N_MINUS_1[32] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x50};

static void scalar(const uint8_t x[40], uint8_t d[32]) {
    uint32_t r[9] = {0}, m[9] = {0};            /* little-endian 32-bit words; r < 2m fits in 257 bits */
    for (int i = 0; i < 8; i++)
        m[i] = get32le((const uint8_t[]){P256_N_MINUS_1[31 - 4 * i], P256_N_MINUS_1[30 - 4 * i],
                                         P256_N_MINUS_1[29 - 4 * i], P256_N_MINUS_1[28 - 4 * i]});
    for (int bit = 0; bit < 320; bit++) {       /* r = 2r + the next bit of x; then r -= m if r >= m */
        uint32_t carry = (x[bit / 8] >> (7 - bit % 8)) & 1u;
        for (int i = 0; i < 9; i++) { uint32_t top = r[i] >> 31; r[i] = (r[i] << 1) | carry; carry = top; }
        int ge = 1;
        for (int i = 8; i >= 0; i--) if (r[i] != m[i]) { ge = r[i] > m[i]; break; }
        if (ge) {
            uint32_t borrow = 0;
            for (int i = 0; i < 9; i++) {
                uint64_t t = (uint64_t)r[i] - m[i] - borrow;
                r[i] = (uint32_t)t; borrow = (uint32_t)(t >> 63);
            }
        }
    }
    for (int i = 0, carry = 1; i < 9 && carry; i++) { r[i]++; carry = r[i] == 0; }   /* + 1 */
    for (int i = 0; i < 8; i++) {
        d[31 - 4 * i] = (uint8_t)r[i]; d[30 - 4 * i] = (uint8_t)(r[i] >> 8);
        d[29 - 4 * i] = (uint8_t)(r[i] >> 16); d[28 - 4 * i] = (uint8_t)(r[i] >> 24);
    }
}
#endif

/* ------------------------------------------------------------------ keys (HAL-21 to HAL-24) */

static cl_tfm_key *find(cl_hal *hal, uint32_t id) {
    for (unsigned i = 0; i < CL_TFM_PKEYS; i++) if (hal->pkeys[i].used && hal->pkeys[i].id == id) return &hal->pkeys[i];
    for (unsigned i = 0; i < CL_TFM_VKEYS; i++) if (hal->vkeys[i].used && hal->vkeys[i].id == id) return &hal->vkeys[i];
    return NULL;
}

static cl_tfm_key *by_serial(cl_hal *hal, uint32_t serial) {
    for (unsigned i = 0; i < CL_TFM_PKEYS; i++) if (hal->pkeys[i].used && hal->pkeys[i].serial == serial) return &hal->pkeys[i];
    for (unsigned i = 0; i < CL_TFM_VKEYS; i++) if (hal->vkeys[i].used && hal->vkeys[i].serial == serial) return &hal->vkeys[i];
    return NULL;
}

/* A key's policy: every use the profile makes of its type. AES serves CBC and GCM, and a P-256 private key ECDSA and
 * ECDH, through PSA's enrollment algorithm. */
static void policy(psa_key_attributes_t *a, uint8_t type, uint32_t len) {
    switch (type) {
    case CL_KEY_AES128: case CL_KEY_AES256:
        psa_set_key_type(a, PSA_KEY_TYPE_AES); psa_set_key_bits(a, len * 8u);
        psa_set_key_usage_flags(a, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
        psa_set_key_algorithm(a, PSA_ALG_CBC_NO_PADDING); psa_set_key_enrollment_algorithm(a, PSA_ALG_GCM);
        break;
    case CL_KEY_HMAC256:
        psa_set_key_type(a, PSA_KEY_TYPE_HMAC); psa_set_key_bits(a, len * 8u);
        psa_set_key_usage_flags(a, PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE);
        psa_set_key_algorithm(a, HMAC);
        break;
    case CL_KEY_EC_P256_PRIVATE:
        psa_set_key_type(a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1)); psa_set_key_bits(a, 256);
        psa_set_key_usage_flags(a, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_VERIFY_HASH | PSA_KEY_USAGE_SIGN_MESSAGE
                                   | PSA_KEY_USAGE_VERIFY_MESSAGE | PSA_KEY_USAGE_DERIVE);
        psa_set_key_algorithm(a, ECDSA); psa_set_key_enrollment_algorithm(a, PSA_ALG_ECDH);
        break;
    default:
        psa_set_key_type(a, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1)); psa_set_key_bits(a, 256);
        psa_set_key_usage_flags(a, PSA_KEY_USAGE_VERIFY_HASH | PSA_KEY_USAGE_VERIFY_MESSAGE);
        psa_set_key_algorithm(a, ECDSA);
        break;
    }
}

/* A new key, from material (m != NULL) or generated by the backend. A persistent key gets a free backend slot that
 * the committed map doesn't name, and its map entry. */
static cl_status add_key(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const uint8_t *m,
                         uint32_t len) {
    bool persistent = storage == CL_STORAGE_PERSISTENT;
    cl_tfm_key *t = persistent ? hal->pkeys : hal->vkeys, *k = NULL;
    unsigned cap = persistent ? CL_TFM_PKEYS : CL_TFM_VKEYS;
    uint32_t slot = 0;
    for (unsigned i = 0; i < cap; i++) if (!t[i].used) { k = &t[i]; break; }
    if (k == NULL) return CL_ERR_CAPACITY;                     /* BP-25 */
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    policy(&a, (uint8_t)type, len);
    if (persistent) {
        bool taken[CL_TFM_SLOTS];
        memcpy(taken, hal->committed, sizeof taken);
        for (unsigned i = 0; i < CL_TFM_PKEYS; i++) if (hal->pkeys[i].used) taken[hal->pkeys[i].slot] = true;
        while (slot < CL_TFM_SLOTS && taken[slot]) slot++;
        if (slot == CL_TFM_SLOTS) return CL_ERR_CAPACITY;
        (void)psa_destroy_key(backend_id(hal, slot));          /* left by a power cut before a sweep */
        psa_set_key_id(&a, backend_id(hal, slot));
    }
    psa_key_id_t psa = 0;
    psa_status_t ps = m != NULL ? psa_import_key(&a, m, len, &psa) : psa_generate_key(&a, &psa);
    psa_reset_key_attributes(&a);
    if (ps != PSA_SUCCESS)
        return m != NULL && (type == CL_KEY_EC_P256_PRIVATE || type == CL_KEY_EC_P256_PUBLIC) ? CL_ERR_MALFORMED : CL_FATAL;
    memset(k, 0, sizeof *k);
    k->used = true; k->id = id; k->type = (uint8_t)type; k->storage = (uint8_t)storage; k->psa = psa;
    k->serial = ++hal->serial;
    if (!persistent) return CL_OK;
    k->slot = (uint8_t)slot; k->fresh = hal->in_txn;
    cl_status s = save_entry(hal, (uint32_t)(k - hal->pkeys));
    if (s != CL_OK) { (void)psa_destroy_key(psa); memset(k, 0, sizeof *k); return s; }
    if (!hal->in_txn) hal->committed[slot] = true;
    return CL_OK;
}

cl_status cl_hal_key_info(cl_hal *hal, uint32_t id, cl_key_type *type, cl_key_storage *storage) {
    TRY(up(hal));
    const cl_tfm_key *k = find(hal, id);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    *type = (cl_key_type)k->type; *storage = (cl_key_storage)k->storage;
    return CL_OK;
}

cl_status cl_hal_key_generate(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage) {
    TRY(up(hal));
    uint32_t len = type == CL_KEY_AES128 ? 16u : 32u;
#ifdef CL_TFM_TEST_HOOKS
    /* The host HAL's generation, from the deterministic generator, before the capacity check. */
    uint8_t m[40];
    cl_status s;
    if (type == CL_KEY_EC_P256_PRIVATE) {
        TRY(drbg(hal, m, 40));
        uint8_t d[32];
        scalar(m, d);
        memcpy(m, d, 32); memset(d, 0, sizeof d);
    } else TRY(drbg(hal, m, len));
    s = add_key(hal, id, type, storage, m, len);
    memset(m, 0, sizeof m);
    return s;
#else
    return add_key(hal, id, type, storage, NULL, len);
#endif
}

cl_status cl_hal_key_import(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const cl_in *material) {
    TRY(up(hal));
    IN(m, material, 0);
    return add_key(hal, id, type, storage, m, material->len);
}

cl_status cl_hal_key_export_public(cl_hal *hal, uint32_t id, const cl_out *out, uint32_t *written) {
    const cl_tfm_key *k = find(hal, id);
    size_t n = 0;
    if (k == NULL) return CL_ERR_NOT_FOUND;
    if (psa_export_public_key(k->psa, hal->out, 65, &n) != PSA_SUCCESS || n != 65) return CL_FATAL;
    return put_out(out, hal->out, 65, written);
}

/* A persistent key the committed map names is destroyed once its deletion commits: by the sweep after the commit,
 * or here, when the deletion commits on its own. One the open transaction created goes at once (JNL-26). */
cl_status cl_hal_key_delete(cl_hal *hal, uint32_t id) {
    TRY(up(hal));
    cl_tfm_key *k = find(hal, id);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    if (k->storage != CL_STORAGE_PERSISTENT) {
        (void)psa_destroy_key(k->psa);
        memset(k, 0, sizeof *k);
        return CL_OK;
    }
    cl_tfm_key was = *k;
    memset(k, 0, sizeof *k);
    cl_status s = save_entry(hal, (uint32_t)(k - hal->pkeys));
    if (s != CL_OK) { *k = was; return s; }
    if (!hal->in_txn) hal->committed[was.slot] = false;
    if (!hal->committed[was.slot]) (void)psa_destroy_key(was.psa);
    return CL_OK;
}

/* Volatile: every volatile and command key (the session's end). Command: the command keys (BP-14). */
cl_status cl_hal_keys_drop(cl_hal *hal, cl_key_storage storage) {
    TRY(up(hal));
    for (unsigned i = 0; i < CL_TFM_VKEYS; i++) {
        cl_tfm_key *k = &hal->vkeys[i];
        if (k->used && (storage == CL_STORAGE_VOLATILE || k->storage == storage)) {
            (void)psa_destroy_key(k->psa);
            memset(k, 0, sizeof *k);
        }
    }
    return CL_OK;
}

/* ------------------------------------------------------------------ one-shot cryptography (HAL-25) */

cl_status cl_hal_digest(cl_hal *hal, cl_digest_alg alg, const cl_in *data, const cl_out *out, uint32_t *written) {
    (void)alg;
    TRY(hash_of(hal, data, hal->out));
    return put_out(out, hal->out, 32, written);
}

cl_status cl_hal_mac(cl_hal *hal, uint32_t key, cl_mac_alg alg, const cl_in *data, const cl_out *out, uint32_t *written) {
    (void)alg;
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    psa_mac_operation_t op = PSA_MAC_OPERATION_INIT;
    size_t n = 0;
    if (psa_mac_sign_setup(&op, k->psa, HMAC) != PSA_SUCCESS) return CL_FATAL;
    cl_status s = feed(hal, data, 0, data->len, mac_sink, &op);
    if (s == CL_OK && (psa_mac_sign_finish(&op, hal->out, 32, &n) != PSA_SUCCESS || n != 32)) s = CL_FATAL;
    (void)psa_mac_abort(&op);
    return s != CL_OK ? s : put_out(out, hal->out, 32, written);
}

static cl_status sign_hash(cl_hal *hal, const cl_tfm_key *k, const uint8_t *h, uint32_t len, const cl_out *out,
                           uint32_t *written) {
    size_t n = 0;
    if (psa_sign_hash(k->psa, ECDSA, h, len, hal->out, 64, &n) != PSA_SUCCESS || n != 64) return CL_FATAL;
    return put_out(out, hal->out, 64, written);
}

/* An invalid signature, of any length, verifies as false: never an error (BP-29). */
static cl_status verify_hash(cl_hal *hal, const cl_tfm_key *k, const uint8_t *h, uint32_t len, const cl_in *signature,
                             bool *valid) {
    *valid = false;
    IN(sig, signature, 1);
    if (signature->len != 64) return CL_OK;
    psa_status_t s = psa_verify_hash(k->psa, ECDSA, h, len, sig, 64);
    if (s == PSA_SUCCESS) { *valid = true; return CL_OK; }
    return (s == PSA_ERROR_INVALID_SIGNATURE || s == PSA_ERROR_INVALID_ARGUMENT) ? CL_OK : CL_FATAL;
}

cl_status cl_hal_sign(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *message, const cl_out *out, uint32_t *written) {
    (void)alg;
    uint8_t h[32];
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    TRY(hash_of(hal, message, h));
    return sign_hash(hal, k, h, 32, out, written);
}

cl_status cl_hal_sign_digest(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *digest, const cl_out *out,
                             uint32_t *written) {
    (void)alg;
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    IN(d, digest, 0);
    return sign_hash(hal, k, d, digest->len, out, written);
}

cl_status cl_hal_verify(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *message, const cl_in *signature, bool *valid) {
    (void)alg;
    uint8_t h[32];
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    TRY(hash_of(hal, message, h));
    return verify_hash(hal, k, h, 32, signature, valid);
}

cl_status cl_hal_verify_digest(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *digest, const cl_in *signature,
                               bool *valid) {
    (void)alg;
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    IN(d, digest, 0);
    return verify_hash(hal, k, d, digest->len, signature, valid);
}

cl_status cl_hal_agree(cl_hal *hal, uint32_t key, const cl_in *peer, const cl_out *out, uint32_t *written) {
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    IN(p, peer, 0);
    if (peer->len != 65 || p[0] != 0x04) return CL_ERR_MALFORMED;        /* an uncompressed point */
    size_t n = 0;
    psa_status_t s = psa_raw_key_agreement(PSA_ALG_ECDH, k->psa, p, 65, hal->out, 32, &n);
    if (s == PSA_ERROR_INVALID_ARGUMENT) return CL_ERR_MALFORMED;        /* not on the curve */
    return s != PSA_SUCCESS || n != 32 ? CL_FATAL : put_out(out, hal->out, 32, written);
}

cl_status cl_hal_derive(cl_hal *hal, cl_kdf_alg alg, const cl_in *secret, const cl_in *salt, const cl_in *info,
                        uint32_t length, const cl_out *out, uint32_t *written) {
    (void)alg;
    IN(ikm, secret, 0); IN(sa, salt, 1); IN(inf, info, 2);
    if (length > 255u * 32u) return CL_ERR_MALFORMED;
    if (length > out->cap || length > CL_TFM_SCRATCH) return CL_ERR_CAPACITY;
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    psa_status_t s = psa_key_derivation_setup(&op, PSA_ALG_HKDF(PSA_ALG_SHA_256));
    if (s == PSA_SUCCESS) s = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, sa, salt->len);
    if (s == PSA_SUCCESS) s = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SECRET, ikm, secret->len);
    if (s == PSA_SUCCESS) s = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO, inf, info->len);
    for (uint32_t done = 0; s == PSA_SUCCESS && done < length; done += CL_TFM_CHUNK)
        s = psa_key_derivation_output_bytes(&op, hal->out + done, min32(length - done, CL_TFM_CHUNK));
    (void)psa_key_derivation_abort(&op);
    return s != PSA_SUCCESS ? CL_FATAL : put_out(out, hal->out, length, written);
}

cl_status cl_hal_cipher(cl_hal *hal, uint32_t key, cl_cipher_alg alg, cl_direction direction, const cl_in *iv,
                        const cl_in *input, const cl_out *out, uint32_t *written) {
    (void)alg;
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    IN(v, iv, 0);
    if (iv->len != 16 || input->len % 16) return CL_ERR_MALFORMED;
    if (input->len > CL_TFM_SCRATCH) return CL_ERR_CAPACITY;
    psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
    size_t n = 0, total = 0;
    psa_status_t s = direction == CL_ENCRYPT ? psa_cipher_encrypt_setup(&op, k->psa, PSA_ALG_CBC_NO_PADDING)
                                             : psa_cipher_decrypt_setup(&op, k->psa, PSA_ALG_CBC_NO_PADDING);
    if (s == PSA_SUCCESS) s = psa_cipher_set_iv(&op, v, 16);
    for (uint32_t done = 0; s == PSA_SUCCESS && done < input->len; ) {
        uint32_t c = min32(input->len - done, CL_TFM_CHUNK);
        const uint8_t *p = hal->chunk;
        if (input->ptr != NULL) p = input->ptr + done;
        else if (input->read(input, done, hal->chunk, c) != CL_OK) s = PSA_ERROR_GENERIC_ERROR;
        if (s == PSA_SUCCESS) s = psa_cipher_update(&op, p, c, hal->out + total, CL_TFM_SCRATCH - total, &n);
        total += n; done += c;
    }
    if (s == PSA_SUCCESS) { s = psa_cipher_finish(&op, hal->out + total, CL_TFM_SCRATCH - total, &n); total += n; }
    (void)psa_cipher_abort(&op);
    if (s != PSA_SUCCESS || total != input->len) return CL_FATAL;
    return put_out(out, hal->out, input->len, written);
}

cl_status cl_hal_aead(cl_hal *hal, uint32_t key, cl_aead_alg alg, cl_direction direction, const cl_in *nonce,
                      const cl_in *aad, const cl_in *input, const cl_out *out, uint32_t *written) {
    (void)alg;
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    if (nonce->len != 12 || (direction == CL_DECRYPT && input->len < 16)) return CL_ERR_MALFORMED;
    uint32_t n = direction == CL_ENCRYPT ? input->len + 16 : input->len - 16, body = direction == CL_ENCRYPT ? input->len : n;
    if (n > out->cap || n > CL_TFM_SCRATCH) return CL_ERR_CAPACITY;      /* before the tag is checked (BP-8) */
    IN(v, nonce, 0);
    uint8_t tag[16];
    if (direction == CL_DECRYPT) {                             /* the tag follows the ciphertext */
        if (input->ptr != NULL) memcpy(tag, input->ptr + body, 16);
        else TRY(input->read(input, body, tag, 16));
    }
    psa_aead_operation_t op = PSA_AEAD_OPERATION_INIT;
    size_t len = 0, total = 0;
    psa_status_t s = direction == CL_ENCRYPT ? psa_aead_encrypt_setup(&op, k->psa, PSA_ALG_GCM)
                                             : psa_aead_decrypt_setup(&op, k->psa, PSA_ALG_GCM);
    if (s == PSA_SUCCESS) s = psa_aead_set_nonce(&op, v, 12);
    if (s == PSA_SUCCESS && feed(hal, aad, 0, aad->len, ad_sink, &op) != CL_OK) s = PSA_ERROR_GENERIC_ERROR;
    for (uint32_t done = 0; s == PSA_SUCCESS && done < body; ) {
        uint32_t c = min32(body - done, CL_TFM_CHUNK);
        const uint8_t *p = hal->chunk;
        if (input->ptr != NULL) p = input->ptr + done;
        else if (input->read(input, done, hal->chunk, c) != CL_OK) s = PSA_ERROR_GENERIC_ERROR;
        if (s == PSA_SUCCESS) s = psa_aead_update(&op, p, c, hal->out + total, CL_TFM_SCRATCH - total, &len);
        total += len; done += c;
    }
    if (s == PSA_SUCCESS && direction == CL_ENCRYPT) {
        size_t t = 0;
        s = psa_aead_finish(&op, hal->out + total, CL_TFM_SCRATCH - total, &len, hal->out + body, 16, &t);
        total += len;
        if (s == PSA_SUCCESS && t != 16) s = PSA_ERROR_GENERIC_ERROR;
        total += t;
    } else if (s == PSA_SUCCESS) {
        s = psa_aead_verify(&op, hal->out + total, CL_TFM_SCRATCH - total, &len, tag, 16);
        total += len;
    }
    (void)psa_aead_abort(&op);
    if (s == PSA_ERROR_INVALID_SIGNATURE) return CL_ERR_AUTH_FAILED;      /* nothing is written (HAL-8) */
    if (s != PSA_SUCCESS || total != n) return CL_FATAL;
    return put_out(out, hal->out, n, written);
}

/* ------------------------------------------------------------------ multi-part cryptography (HAL-26, HAL-27) */

typedef struct {
    uint8_t purpose;                 /* cl_op_purpose */
    uint32_t serial;                 /* its key; 0 for a digest */
    union { psa_hash_operation_t hash; psa_mac_operation_t mac; } u;
} tfm_op;

_Static_assert(sizeof(tfm_op) <= CL_HAL_OP_CTX_SIZE, "CL_HAL_OP_CTX_SIZE holds an operation (HAL-27)");
_Static_assert(_Alignof(tfm_op) <= CL_HAL_OP_CTX_ALIGN, "CL_HAL_OP_CTX_ALIGN aligns an operation (HAL-27)");

/* Its key, or NULL once deleted, even if another key now has the same identifier (HAL-26). */
static const cl_tfm_key *op_key(cl_hal *hal, const tfm_op *o, bool *gone) {
    *gone = false;
    if (o->purpose == CL_OP_DIGEST) return NULL;
    const cl_tfm_key *k = by_serial(hal, o->serial);
    *gone = k == NULL;
    return k;
}

cl_status cl_hal_op_begin(cl_hal *hal, void *ctx, cl_op_purpose purpose, uint32_t key, unsigned alg) {
    (void)alg;
    tfm_op *o = (tfm_op *)ctx;
    memset(o, 0, sizeof *o);                       /* all-zero is a valid initial PSA operation */
    o->purpose = (uint8_t)purpose;
    if (purpose == CL_OP_DIGEST) return psa_hash_setup(&o->u.hash, PSA_ALG_SHA_256) == PSA_SUCCESS ? CL_OK : CL_FATAL;
    const cl_tfm_key *k = find(hal, key);
    if (k == NULL) return CL_ERR_NOT_FOUND;
    o->serial = k->serial;
    if (purpose != CL_OP_MAC) return psa_hash_setup(&o->u.hash, PSA_ALG_SHA_256) == PSA_SUCCESS ? CL_OK : CL_FATAL;
    return psa_mac_sign_setup(&o->u.mac, k->psa, HMAC) == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

cl_status cl_hal_op_update(cl_hal *hal, void *ctx, const cl_in *data) {
    tfm_op *o = (tfm_op *)ctx;
    bool gone;
    (void)op_key(hal, o, &gone);
    if (gone) return CL_ERR_INVALID_STATE;
    return o->purpose == CL_OP_MAC ? feed(hal, data, 0, data->len, mac_sink, &o->u.mac)
                                   : feed(hal, data, 0, data->len, hash_sink, &o->u.hash);
}

cl_status cl_hal_op_abort(cl_hal *hal, void *ctx) {
    (void)hal;
    tfm_op *o = (tfm_op *)ctx;
    if (o->purpose == CL_OP_MAC) (void)psa_mac_abort(&o->u.mac); else (void)psa_hash_abort(&o->u.hash);
    memset(o, 0, sizeof *o);
    return CL_OK;
}

cl_status cl_hal_op_finish(cl_hal *hal, void *ctx, const cl_out *out, uint32_t *written) {
    tfm_op *o = (tfm_op *)ctx;
    bool gone;
    const cl_tfm_key *k = op_key(hal, o, &gone);
    if (gone || o->purpose == CL_OP_VERIFY) return CL_ERR_INVALID_STATE;
    uint32_t size = o->purpose == CL_OP_SIGN ? 64u : 32u;
    if (out->cap < size) return CL_ERR_CAPACITY;    /* before finishing, so the context is unchanged (HAL-26) */
    size_t n = 0;
    psa_status_t s;
    if (o->purpose == CL_OP_DIGEST) s = psa_hash_finish(&o->u.hash, hal->out, 32, &n);
    else if (o->purpose == CL_OP_MAC) s = psa_mac_sign_finish(&o->u.mac, hal->out, 32, &n);
    else {
        uint8_t h[32];
        s = psa_hash_finish(&o->u.hash, h, 32, &n);
        if (s == PSA_SUCCESS) s = psa_sign_hash(k->psa, ECDSA, h, 32, hal->out, 64, &n);
    }
    (void)cl_hal_op_abort(hal, ctx);
    if (s != PSA_SUCCESS || n != size) return CL_FATAL;
    return put_out(out, hal->out, size, written);
}

cl_status cl_hal_op_finish_verify(cl_hal *hal, void *ctx, const cl_in *signature, bool *valid) {
    tfm_op *o = (tfm_op *)ctx;
    bool gone;
    const cl_tfm_key *k = op_key(hal, o, &gone);
    *valid = false;
    if (gone || o->purpose != CL_OP_VERIFY) return CL_ERR_INVALID_STATE;
    uint8_t h[32];
    size_t n = 0;
    psa_status_t s = psa_hash_finish(&o->u.hash, h, 32, &n);
    (void)cl_hal_op_abort(hal, ctx);
    if (s != PSA_SUCCESS) return CL_FATAL;
    return verify_hash(hal, k, h, 32, signature, valid);
}

/* ------------------------------------------------------------------ randomness (HAL-28) */

cl_status cl_hal_random(cl_hal *hal, const cl_out *out) {
    if (out->cap > CL_TFM_SCRATCH) return CL_ERR_CAPACITY;
#ifdef CL_TFM_TEST_HOOKS
    TRY(drbg(hal, hal->out, out->cap));
#else
    if (psa_generate_random(hal->out, out->cap) != PSA_SUCCESS) return CL_FATAL;
#endif
    return put_out(out, hal->out, out->cap, NULL);
}

/* ------------------------------------------------------------------ test hooks (HAL-31) */
#ifdef CL_TFM_TEST_HOOKS
cl_status cl_hal_test_seed(cl_hal *hal, const uint8_t *seed, uint32_t len) {
    if (len > sizeof hal->seed) return CL_ERR_CAPACITY;
    memcpy(hal->seed, seed, len); hal->seed_len = len; hal->counter = 0;
    return CL_OK;
}

cl_status cl_hal_test_interrupt_commit(cl_hal *hal, uint32_t n) { hal->store->cut_at = n; return CL_OK; }

static unsigned resource(cl_hal *hal, uint32_t id) {
    for (unsigned i = 0; i < CL_TFM_RESOURCES; i++) if (hal->res[i].used && hal->res[i].id == id) return i;
    return CL_TFM_RESOURCES;
}

cl_status cl_hal_test_resource_create(cl_hal *hal, uint32_t id, uint32_t kind) {
    if (resource(hal, id) < CL_TFM_RESOURCES) return CL_ERR_ALREADY_EXISTS;
    for (unsigned i = 0; i < CL_TFM_RESOURCES; i++)
        if (!hal->res[i].used) { hal->res[i].used = true; hal->res[i].id = id; hal->res[i].kind = kind; hal->res[i].value = 0; return CL_OK; }
    return CL_ERR_CAPACITY;
}

cl_status cl_hal_test_resource_get(cl_hal *hal, uint32_t id, uint32_t *kind, uint32_t *value) {
    unsigned i = resource(hal, id);
    if (i == CL_TFM_RESOURCES) return CL_ERR_NOT_FOUND;
    *kind = hal->res[i].kind; *value = hal->res[i].value;
    return CL_OK;
}

cl_status cl_hal_test_resource_set(cl_hal *hal, uint32_t id, uint32_t value) {
    unsigned i = resource(hal, id);
    if (i == CL_TFM_RESOURCES) return CL_ERR_NOT_FOUND;
    hal->res[i].value = value;
    return CL_OK;
}

cl_status cl_hal_test_resource_delete(cl_hal *hal, uint32_t id) {
    unsigned i = resource(hal, id);
    if (i == CL_TFM_RESOURCES) return CL_ERR_NOT_FOUND;
    memset(&hal->res[i], 0, sizeof hal->res[i]);
    return CL_OK;
}
#endif
