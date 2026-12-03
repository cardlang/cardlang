/*
 * hal_check.c - one fixed sequence of HAL calls, the same on every HAL (hal_check.h).
 *
 * C11, no heap, no I/O.
 */
#include <string.h>
#include "hal_check.h"

typedef struct {
    const cl_hal_check_target *t;
    cl_hal *hal;
    uint64_t hash;                   /* FNV-1a over this section's records */
    uint32_t calls;
    char odd[160];                   /* this section's calls that didn't return CL_OK: " call=status" */
    uint32_t odd_len;
    char *report;
    uint32_t cap, len;
    bool full;
} check;

static void mix(check *c, const uint8_t *b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) { c->hash ^= b[i]; c->hash *= 0x100000001B3ull; }
}

/* One call's record: its status, then its output. */
static void rec(check *c, cl_status s, const uint8_t *out, uint32_t n) {
    uint8_t h[6] = {(uint8_t)(s >> 8), (uint8_t)s, (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
    mix(c, h, sizeof h);
    if (s == CL_OK && out != NULL) mix(c, out, n);
    if (s != CL_OK && c->odd_len + 10 < sizeof c->odd) {
        char *o = c->odd + c->odd_len;
        uint32_t k = 0, v = c->calls;
        char num[4];
        do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < sizeof num);
        o[0] = ' ';
        for (uint32_t i = 0; i < k; i++) o[1 + i] = num[k - 1 - i];
        o[1 + k] = '=';
        for (int i = 0; i < 4; i++) o[2 + k + i] = "0123456789abcdef"[(s >> (12 - 4 * i)) & 15];
        c->odd_len += 6 + k;
    }
    c->calls++;
}

static void rec_bool(check *c, cl_status s, bool v) { uint8_t b = v; rec(c, s, &b, 1); }

/* A call, then its record: the call runs first, since it sets the length and outputs the record reads. */
#define R(call, out, n) do { cl_status s_ = (call); rec(c, s_, (out), (n)); } while (0)
#define RB(call, v) do { cl_status s_ = (call); rec_bool(c, s_, (v)); } while (0)

static void put(check *c, const char *s) {
    for (; *s; s++) {
        if (c->len + 1 >= c->cap) { c->full = true; return; }
        c->report[c->len++] = *s;
    }
}

static void begin(check *c) { c->hash = 0xCBF29CE484222325ull; c->calls = 0; c->odd_len = 0; }

static void end(check *c, const char *name) {
    char num[24], hex[17];
    uint32_t v = c->calls, i = sizeof num - 1;
    num[i] = 0;
    do { num[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int k = 0; k < 16; k++) hex[k] = "0123456789abcdef"[(c->hash >> (60 - 4 * k)) & 15];
    hex[16] = 0;
    c->odd[c->odd_len] = 0;
    put(c, name); put(c, " "); put(c, num + i); put(c, " "); put(c, hex); put(c, c->odd); put(c, "\n");
}

static cl_in in_bytes(const uint8_t *p, uint32_t n) { cl_in in = {p, n, NULL, NULL}; return in; }
static cl_out out_bytes(uint8_t *p, uint32_t cap) { cl_out o = {p, cap, NULL, NULL}; return o; }

/* An input in persistent storage, from offset 0, read through the HAL, as the VM passes one (HAL-11). */
static cl_status read_stored(const cl_in *in, uint32_t off, uint8_t *dst, uint32_t n) {
    return cl_hal_read((cl_hal *)in->ctx, off, dst, n);
}

static cl_in in_stored(cl_hal *hal, uint32_t n) {
    cl_in in = {NULL, n, read_stored, hal};
    return in;
}

static cl_status write_bytes(cl_hal *hal, uint32_t off, const uint8_t *src, uint32_t n) {
    cl_status s = cl_hal_update_begin(hal, off, n);
    if (s != CL_OK) return s;
    s = cl_hal_update_write(hal, off, src, n);
    if (s != CL_OK) { (void)cl_hal_update_abort(hal); return s; }
    return cl_hal_update_end(hal);
}

static void read_rec(check *c, uint32_t off, uint32_t n) {
    uint8_t b[64];
    cl_status s = cl_hal_read(c->hal, off, b, n);
    R(s, b, n);
}

static void restart(check *c) { c->t->restart(c->t->ctx); }

static void storage(check *c) {
    cl_hal *h = c->hal;
    uint8_t a[32], b[16];
    for (int i = 0; i < 32; i++) a[i] = (uint8_t)(i * 7 + 1);
    for (int i = 0; i < 16; i++) b[i] = (uint8_t)(0xA0 + i);
    begin(c);
    read_rec(c, 0, 32);                                         /* a new partition reads as zero */
    R(write_bytes(h, 0, a, 32), NULL, 0);
    read_rec(c, 0, 32);
    R(cl_hal_txn_begin(h), NULL, 0);                      /* read-your-writes, then abort */
    R(write_bytes(h, 100, b, 16), NULL, 0);
    read_rec(c, 96, 24);
    R(cl_hal_txn_abort(h), NULL, 0);
    read_rec(c, 96, 24);
    R(cl_hal_txn_begin(h), NULL, 0);                      /* commit */
    R(write_bytes(h, 100, b, 16), NULL, 0);
    R(write_bytes(h, 120, a, 8), NULL, 0);
    R(cl_hal_txn_commit(h), NULL, 0);
    read_rec(c, 96, 40);
    R(cl_hal_update_begin(h, 200, 8), NULL, 0);            /* an open update is invisible, then aborted */
    R(cl_hal_update_write(h, 200, b, 8), NULL, 0);
    read_rec(c, 200, 8);
    R(cl_hal_update_abort(h), NULL, 0);
    read_rec(c, 200, 8);
    R(cl_hal_copy(h, 8, 0, 32), NULL, 0);                  /* overlapping: the whole source first */
    read_rec(c, 0, 48);
    end(c, "storage");

    begin(c);                                                   /* everything committed survives a restart */
    restart(c);
    read_rec(c, 0, 48);
    read_rec(c, 96, 40);
    end(c, "restart");

    begin(c);                                                   /* a power cut at a commit undoes it */
    R(cl_hal_test_interrupt_commit(h, 1), NULL, 0);
    R(write_bytes(h, 0, b, 16), NULL, 0);
    restart(c);
    read_rec(c, 0, 16);
    R(cl_hal_test_interrupt_commit(h, 2), NULL, 0);        /* the second commit from now */
    R(write_bytes(h, 300, b, 4), NULL, 0);
    R(cl_hal_txn_begin(h), NULL, 0);
    R(write_bytes(h, 0, b, 16), NULL, 0);
    R(write_bytes(h, 304, b, 4), NULL, 0);
    R(cl_hal_txn_commit(h), NULL, 0);
    restart(c);
    read_rec(c, 0, 16);
    read_rec(c, 300, 8);
    end(c, "interrupt");
}

static uint8_t big[3000];

static void digests(check *c) {
    cl_hal *h = c->hal;
    uint8_t d[32];
    uint32_t w = 0;
    cl_in in;
    cl_out o = out_bytes(d, sizeof d);
    for (uint32_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 31 + (i >> 8));
    begin(c);
    in = in_bytes((const uint8_t *)"abc", 3);
    R(cl_hal_digest(h, CL_DIGEST_SHA256, &in, &o, &w), d, w);
    in = in_bytes(big, sizeof big);
    R(cl_hal_digest(h, CL_DIGEST_SHA256, &in, &o, &w), d, w);
    in = in_stored(h, 48);
    R(cl_hal_digest(h, CL_DIGEST_SHA256, &in, &o, &w), d, w);
    o.cap = 31;
    in = in_bytes(big, 10);
    R(cl_hal_digest(h, CL_DIGEST_SHA256, &in, &o, &w), NULL, 0);   /* too small: CL_ERR_CAPACITY */
    end(c, "digest");

    uint8_t r[48];
    begin(c);
    R(cl_hal_test_seed(h, (const uint8_t *)"hal-check", 9), NULL, 0);
    o = out_bytes(r, sizeof r);
    R(cl_hal_random(h, &o), r, sizeof r);
    o.cap = 5;
    R(cl_hal_random(h, &o), r, 5);
    end(c, "random");
}

/* Key identifiers of the check. */
enum { K_AES128 = 1, K_AES256 = 2, K_HMAC = 3, K_EC = 4, K_EC_PUB = 5, K_EC_VOL = 6, K_NEW = 7 };

static void key_info_rec(check *c, uint32_t id) {
    cl_key_type type = CL_KEY_AES128;
    cl_key_storage storage = CL_STORAGE_PERSISTENT;
    cl_status s = cl_hal_key_info(c->hal, id, &type, &storage);
    uint8_t b[2] = {(uint8_t)type, (uint8_t)storage};
    R(s, b, 2);
}

static uint8_t pub4[65], sig[64];

static void keys(check *c) {
    cl_hal *h = c->hal;
    uint32_t w = 0;
    cl_out o = out_bytes(pub4, sizeof pub4);
    begin(c);
    R(cl_hal_key_generate(h, K_AES128, CL_KEY_AES128, CL_STORAGE_PERSISTENT), NULL, 0);
    R(cl_hal_key_generate(h, K_AES256, CL_KEY_AES256, CL_STORAGE_VOLATILE), NULL, 0);
    R(cl_hal_key_generate(h, K_HMAC, CL_KEY_HMAC256, CL_STORAGE_PERSISTENT), NULL, 0);
    R(cl_hal_key_generate(h, K_EC, CL_KEY_EC_P256_PRIVATE, CL_STORAGE_PERSISTENT), NULL, 0);
    R(cl_hal_key_export_public(h, K_EC, &o, &w), pub4, w);
    cl_in in = in_bytes(pub4, 65);
    R(cl_hal_key_import(h, K_EC_PUB, CL_KEY_EC_P256_PUBLIC, CL_STORAGE_PERSISTENT, &in), NULL, 0);
    uint8_t bad[65];
    memcpy(bad, pub4, 65);
    bad[64] ^= 1;                                               /* not on the curve */
    in = in_bytes(bad, 65);
    R(cl_hal_key_import(h, 99, CL_KEY_EC_P256_PUBLIC, CL_STORAGE_VOLATILE, &in), NULL, 0);
    for (uint32_t id = 1; id <= 7; id++) key_info_rec(c, id);
    uint8_t p[65];
    o = out_bytes(p, sizeof p);
    R(cl_hal_key_export_public(h, K_EC_PUB, &o, &w), p, w);
    o.cap = 64;
    R(cl_hal_key_export_public(h, K_EC, &o, &w), NULL, 0);          /* CL_ERR_CAPACITY */
    end(c, "keys");
}

static void macs(check *c) {
    cl_hal *h = c->hal;
    uint8_t m[32];
    uint32_t w = 0;
    _Alignas(CL_HAL_OP_CTX_ALIGN) uint8_t ctx[CL_HAL_OP_CTX_SIZE];
    cl_out o = out_bytes(m, sizeof m);
    cl_in in = in_bytes(big, 2000);
    begin(c);
    R(cl_hal_mac(h, K_HMAC, CL_MAC_HMAC_SHA256, &in, &o, &w), m, w);
    R(cl_hal_op_begin(h, ctx, CL_OP_MAC, K_HMAC, CL_MAC_HMAC_SHA256), NULL, 0);
    in = in_bytes(big, 1500);
    R(cl_hal_op_update(h, ctx, &in), NULL, 0);
    in = in_bytes(big + 1500, 500);
    R(cl_hal_op_update(h, ctx, &in), NULL, 0);
    R(cl_hal_op_finish(h, ctx, &o, &w), m, w);              /* the same as the one-shot MAC */
    R(cl_hal_op_begin(h, ctx, CL_OP_DIGEST, 0, CL_DIGEST_SHA256), NULL, 0);
    in = in_bytes(big, 3000);
    R(cl_hal_op_update(h, ctx, &in), NULL, 0);
    R(cl_hal_op_finish(h, ctx, &o, &w), m, w);
    end(c, "mac");
}

static void signatures(check *c) {
    cl_hal *h = c->hal;
    uint32_t w = 0;
    bool valid = false;
    uint8_t d[32], s2[64];
    _Alignas(CL_HAL_OP_CTX_ALIGN) uint8_t ctx[CL_HAL_OP_CTX_SIZE];
    cl_out o = out_bytes(sig, sizeof sig);
    cl_in msg = in_bytes(big, 1200), sg;
    begin(c);
    R(cl_hal_sign(h, K_EC, CL_SIG_ECDSA_P256_SHA256, &msg, &o, &w), sig, w);   /* deterministic (RFC 6979) */
    sg = in_bytes(sig, 64);
    RB(cl_hal_verify(h, K_EC_PUB, CL_SIG_ECDSA_P256_SHA256, &msg, &sg, &valid), valid);
    RB(cl_hal_verify(h, K_EC, CL_SIG_ECDSA_P256_SHA256, &msg, &sg, &valid), valid);
    memcpy(s2, sig, 64);
    s2[10] ^= 0x40;
    sg = in_bytes(s2, 64);
    RB(cl_hal_verify(h, K_EC_PUB, CL_SIG_ECDSA_P256_SHA256, &msg, &sg, &valid), valid);
    sg = in_bytes(sig, 63);                                     /* any length: invalid, not an error */
    RB(cl_hal_verify(h, K_EC_PUB, CL_SIG_ECDSA_P256_SHA256, &msg, &sg, &valid), valid);
    cl_out od = out_bytes(d, sizeof d);
    R(cl_hal_digest(h, CL_DIGEST_SHA256, &msg, &od, &w), d, w);
    cl_in din = in_bytes(d, 32);
    o = out_bytes(s2, sizeof s2);
    R(cl_hal_sign_digest(h, K_EC, CL_SIG_ECDSA_P256_SHA256, &din, &o, &w), s2, w);   /* the same signature */
    sg = in_bytes(s2, 64);
    RB(cl_hal_verify_digest(h, K_EC_PUB, CL_SIG_ECDSA_P256_SHA256, &din, &sg, &valid), valid);
    R(cl_hal_op_begin(h, ctx, CL_OP_SIGN, K_EC, CL_SIG_ECDSA_P256_SHA256), NULL, 0);
    cl_in part = in_bytes(big, 700);
    R(cl_hal_op_update(h, ctx, &part), NULL, 0);
    part = in_bytes(big + 700, 500);
    R(cl_hal_op_update(h, ctx, &part), NULL, 0);
    R(cl_hal_op_finish(h, ctx, &o, &w), s2, w);
    R(cl_hal_op_begin(h, ctx, CL_OP_VERIFY, K_EC_PUB, CL_SIG_ECDSA_P256_SHA256), NULL, 0);
    R(cl_hal_op_update(h, ctx, &msg), NULL, 0);
    sg = in_bytes(sig, 64);
    RB(cl_hal_op_finish_verify(h, ctx, &sg, &valid), valid);
    end(c, "sign");
}

static void agreement(check *c) {
    cl_hal *h = c->hal;
    uint32_t w = 0;
    uint8_t p6[65], z1[32], z2[32];
    cl_out o = out_bytes(p6, sizeof p6);
    begin(c);
    R(cl_hal_key_generate(h, K_EC_VOL, CL_KEY_EC_P256_PRIVATE, CL_STORAGE_VOLATILE), NULL, 0);
    R(cl_hal_key_export_public(h, K_EC_VOL, &o, &w), p6, w);
    cl_in peer = in_bytes(p6, 65);
    o = out_bytes(z1, sizeof z1);
    R(cl_hal_agree(h, K_EC, &peer, &o, &w), z1, w);
    peer = in_bytes(pub4, 65);
    o = out_bytes(z2, sizeof z2);
    R(cl_hal_agree(h, K_EC_VOL, &peer, &o, &w), z2, w);    /* the same secret */
    uint8_t bad[65];
    memcpy(bad, p6, 65);
    bad[0] = 0x05;
    peer = in_bytes(bad, 65);
    R(cl_hal_agree(h, K_EC, &peer, &o, &w), NULL, 0);      /* CL_ERR_MALFORMED */
    end(c, "agree");
}

static void derivation(check *c) {
    cl_hal *h = c->hal;
    uint32_t w = 0;
    uint8_t ikm[22], salt[13], info[10], okm[82];
    memset(ikm, 0x0b, sizeof ikm);
    for (int i = 0; i < 13; i++) salt[i] = (uint8_t)i;
    for (int i = 0; i < 10; i++) info[i] = (uint8_t)(0xf0 + i);
    cl_in a = in_bytes(ikm, 22), b = in_bytes(salt, 13), d = in_bytes(info, 10), e = in_bytes(NULL, 0);
    cl_out o = out_bytes(okm, sizeof okm);
    begin(c);
    R(cl_hal_derive(h, CL_KDF_HKDF_SHA256, &a, &b, &d, 42, &o, &w), okm, w);   /* RFC 5869, case 1 */
    R(cl_hal_derive(h, CL_KDF_HKDF_SHA256, &a, &e, &e, 82, &o, &w), okm, w);   /* no salt or info */
    o.cap = 10;
    R(cl_hal_derive(h, CL_KDF_HKDF_SHA256, &a, &b, &d, 42, &o, &w), NULL, 0);   /* CL_ERR_CAPACITY */
    end(c, "derive");
}

static void ciphers(check *c) {
    cl_hal *h = c->hal;
    uint32_t w = 0;
    uint8_t iv[16], ct[96], pt[96], nonce[12], aad[20];
    for (int i = 0; i < 16; i++) iv[i] = (uint8_t)(i * 3);
    for (int i = 0; i < 12; i++) nonce[i] = (uint8_t)(0x30 + i);
    for (int i = 0; i < 20; i++) aad[i] = (uint8_t)(0x80 + i);
    cl_in v = in_bytes(iv, 16), data = in_bytes(big, 64);
    cl_out o = out_bytes(ct, sizeof ct);
    begin(c);
    R(cl_hal_cipher(h, K_AES128, CL_CIPHER_AES_CBC_NO_PADDING, CL_ENCRYPT, &v, &data, &o, &w), ct, w);
    cl_in cin = in_bytes(ct, 64);
    o = out_bytes(pt, sizeof pt);
    R(cl_hal_cipher(h, K_AES128, CL_CIPHER_AES_CBC_NO_PADDING, CL_DECRYPT, &v, &cin, &o, &w), pt, w);
    data = in_bytes(big, 60);
    R(cl_hal_cipher(h, K_AES128, CL_CIPHER_AES_CBC_NO_PADDING, CL_ENCRYPT, &v, &data, &o, &w), NULL, 0);
    end(c, "cipher");

    cl_in n = in_bytes(nonce, 12), ad = in_bytes(aad, 20);
    begin(c);
    data = in_bytes(big, 80);
    o = out_bytes(ct, sizeof ct);
    R(cl_hal_aead(h, K_AES256, CL_AEAD_AES_GCM, CL_ENCRYPT, &n, &ad, &data, &o, &w), ct, w);
    cin = in_bytes(ct, 96);
    o = out_bytes(pt, sizeof pt);
    R(cl_hal_aead(h, K_AES256, CL_AEAD_AES_GCM, CL_DECRYPT, &n, &ad, &cin, &o, &w), pt, w);
    ct[5] ^= 1;
    R(cl_hal_aead(h, K_AES256, CL_AEAD_AES_GCM, CL_DECRYPT, &n, &ad, &cin, &o, &w), NULL, 0);
    data = in_bytes(big, 0);
    o = out_bytes(ct, sizeof ct);
    R(cl_hal_aead(h, K_AES128, CL_AEAD_AES_GCM, CL_ENCRYPT, &n, &ad, &data, &o, &w), ct, w);   /* a tag alone */
    end(c, "aead");
}

static void key_transactions(check *c) {
    cl_hal *h = c->hal;
    uint32_t w = 0;
    uint8_t s2[64];
    cl_in msg = in_bytes(big, 1200);
    cl_out o = out_bytes(s2, sizeof s2);
    begin(c);
    R(cl_hal_txn_begin(h), NULL, 0);                      /* aborted: the new key goes, the deleted one stays */
    R(cl_hal_key_generate(h, K_NEW, CL_KEY_HMAC256, CL_STORAGE_PERSISTENT), NULL, 0);
    R(cl_hal_key_delete(h, K_AES128), NULL, 0);
    key_info_rec(c, K_NEW);
    key_info_rec(c, K_AES128);
    R(cl_hal_txn_abort(h), NULL, 0);
    key_info_rec(c, K_NEW);
    key_info_rec(c, K_AES128);
    R(cl_hal_txn_begin(h), NULL, 0);                      /* committed */
    R(cl_hal_key_delete(h, K_HMAC), NULL, 0);
    R(cl_hal_key_generate(h, K_NEW, CL_KEY_AES256, CL_STORAGE_PERSISTENT), NULL, 0);
    R(cl_hal_key_delete(h, K_NEW), NULL, 0);              /* created and deleted in one transaction */
    R(cl_hal_key_generate(h, K_NEW, CL_KEY_AES128, CL_STORAGE_PERSISTENT), NULL, 0);
    R(cl_hal_txn_commit(h), NULL, 0);
    for (uint32_t id = 1; id <= 7; id++) key_info_rec(c, id);
    R(cl_hal_test_interrupt_commit(h, 1), NULL, 0);       /* a key change cut at its commit */
    R(cl_hal_key_delete(h, K_NEW), NULL, 0);
    restart(c);                                                 /* persistent keys stay, the others go */
    for (uint32_t id = 1; id <= 7; id++) key_info_rec(c, id);
    R(cl_hal_sign(h, K_EC, CL_SIG_ECDSA_P256_SHA256, &msg, &o, &w), s2, w);
    R(memcmp(s2, sig, 64) == 0 ? CL_OK : CL_ERR_INVALID_STATE, NULL, 0);   /* the same key as before */
    end(c, "key-txn");

    begin(c);
    R(cl_hal_key_generate(h, K_AES256, CL_KEY_AES256, CL_STORAGE_VOLATILE), NULL, 0);
    R(cl_hal_key_generate(h, K_EC_VOL, CL_KEY_AES128, CL_STORAGE_COMMAND), NULL, 0);
    R(cl_hal_keys_drop(h, CL_STORAGE_COMMAND), NULL, 0);
    key_info_rec(c, K_AES256);
    key_info_rec(c, K_EC_VOL);
    R(cl_hal_keys_drop(h, CL_STORAGE_VOLATILE), NULL, 0);
    key_info_rec(c, K_AES256);
    R(cl_hal_key_delete(h, K_EC_PUB), NULL, 0);
    R(cl_hal_key_delete(h, K_EC_PUB), NULL, 0);           /* CL_ERR_NOT_FOUND */
    end(c, "drop");
}

uint32_t cl_hal_check(const cl_hal_check_target *t, char *report, uint32_t cap) {
    check c;
    memset(&c, 0, sizeof c);
    c.t = t; c.hal = t->hal; c.report = report; c.cap = cap;
    storage(&c);
    digests(&c);
    keys(&c);
    macs(&c);
    signatures(&c);
    agreement(&c);
    derivation(&c);
    ciphers(&c);
    key_transactions(&c);
    if (c.full || cap == 0) return 0;
    report[c.len] = 0;
    return c.len;
}
