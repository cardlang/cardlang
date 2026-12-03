/*
 * cardlang_partition.c - the CARDLANG secure partition: the C VM, one context for each applet built into the firmware
 * (applets.h), on the HAL of TF-M, behind one service (cardlang_tfm.h).
 *
 * At start it opens the storage journal, with one data partition, one key map and one install record for each applet,
 * loads each applet's image, and resumes those that are installed. Each applet has its own VM context, HAL context, SESSION and STACK areas and operation contexts,
 * taken from one arena; the C stack is the partition's, since one applet runs at a time.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "psa/service.h"
#include "psa_manifest/cardlang_partition.h"
#include "applets.h"
#include "cardlang_tfm.h"
#include "cl_vm.h"
#include "hal_tfm.h"
#ifdef CL_TFM_TEST_HOOKS
#include "hal_check.h"
#endif

#ifndef CARDLANG_TFM_ARENA
#define CARDLANG_TFM_ARENA 16384u    /* the applets' SESSION, STACK and operation areas */
#endif
#ifndef CARDLANG_TFM_INSTRUCTIONS
#define CARDLANG_TFM_INSTRUCTIONS 1000000u /* instructions per entry (VEX-42) */
#endif
#define SELECT_CAP 256u              /* the response capacity of on_select */
#define LOAD_MAX 32768u              /* the largest image a test build loads into RAM */

typedef struct {
    cl_vm vm;
    cl_hal hal;
    bool loaded, other_data, deselected;
    uint8_t status;                  /* the image's cl_load_status, or CARDLANG_TFM_NO_ROOM */
    uint8_t binding;                 /* 1 ISO 7816, 2 raw (IMG-4) */
} applet;

static cl_tfm_store store;
static applet apps[CL_TFM_APPS];
static uint32_t app_count;
static const cardlang_applet *table = cardlang_applets;      /* the applets built in, or the one loaded */
#ifdef CL_TFM_TEST_HOOKS
static _Alignas(4) uint8_t load_image[LOAD_MAX];
static cardlang_applet load_entry = {"loaded", load_image, 0, {0}};
#endif
static _Alignas(8) uint8_t arena[CARDLANG_TFM_ARENA];
static uint32_t arena_used;
static uint8_t req[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];
static uint8_t resp[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t *take(uint32_t n)
{
    uint8_t *p;
    n = (n + 7u) & ~7u;
    if (n == 0) n = 8;
    if (n > CARDLANG_TFM_ARENA - arena_used) {
        return NULL;
    }
    p = arena + arena_used;
    arena_used += n;
    memset(p, 0, n);
    return p;
}

/* What an install record says is installed: SHA-256 of the applet's name and its storage fingerprint (IMG-14). The
 * fingerprint alone would let one applet take over the data of another of the same shape. */
static bool identity(uint32_t i, uint8_t out[CL_TFM_IDENTITY])
{
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    size_t n = 0;
    bool ok = psa_hash_setup(&op, PSA_ALG_SHA_256) == PSA_SUCCESS
              && psa_hash_update(&op, (const uint8_t *)table[i].name, strlen(table[i].name)) == PSA_SUCCESS
              && psa_hash_update(&op, table[i].image + CL_IMAGE_FINGERPRINT, 32) == PSA_SUCCESS
              && psa_hash_finish(&op, out, CL_TFM_IDENTITY, &n) == PSA_SUCCESS;
    (void)psa_hash_abort(&op);
    return ok && n == CL_TFM_IDENTITY;
}

/* Resume a loaded applet if it's the one installed (VEX-43). If another is, or if the record can't be read, the
 * applet isn't available, and its storage stays as it is. */
static void resume(uint32_t i)
{
    applet *p = &apps[i];
    uint8_t stored[CL_TFM_IDENTITY], mine[CL_TFM_IDENTITY];
    bool installed = false;

    if (cl_tfm_install_read(&p->hal, &installed, stored) != CL_OK || !identity(i, mine)) {
        p->loaded = false;
    } else if (installed && memcmp(stored, mine, sizeof mine) != 0) {
        p->loaded = false;
        p->other_data = true;
    } else if (installed) {
        (void)cl_vm_resume(&p->vm);
    }
}

/* Open the storage and load every applet. The journal formats a region that holds no journal yet (JNL-6). Storage it
 * can't use, such as another layout's, stays as it is, and no applet starts (JNL-24). */
static void start_applets(bool erase)
{
    uint32_t sizes[CL_TFM_APPS], count = table == cardlang_applets ? cardlang_applet_count : 1;
    cl_status s;

    memset(apps, 0, sizeof apps);
    arena_used = 0;
    app_count = count < CL_TFM_APPS ? count : CL_TFM_APPS;
    if (app_count == 0) {
        return;
    }
    for (uint32_t i = 0; i < app_count; i++) {
        apps[i].status = CARDLANG_TFM_NO_ROOM;
        sizes[i] = table[i].size >= CL_IMAGE_HEADER ? le32(table[i].image + 12) : 0;
    }
    if (erase && cl_tfm_store_erase(&store) != CL_OK) {
        return;
    }
    s = cl_tfm_store_open(&store, sizes, app_count);
    if (s != CL_OK) {
        return;
    }
    for (uint32_t i = 0; i < app_count; i++) {
        const cardlang_applet *a = &table[i];
        applet *p = &apps[i];
        if (a->size < CL_IMAGE_HEADER || cl_tfm_hal_init(&p->hal, &store, i) != CL_OK) {
            continue;
        }
        uint32_t session = le32(a->image + 16), stack = le32(a->image + 20);
        uint8_t *ses = take(session), *stk = take(stack), *ops = take(CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE);
        if (ses == NULL || stk == NULL || ops == NULL) {
            continue;
        }
        p->binding = a->image[7];
        cl_config cfg = {ses, session, stk, stack, CARDLANG_TFM_INSTRUCTIONS, p->binding,
#ifdef CL_TFM_TEST_HOOKS
                         true,
#else
                         false,
#endif
                         ops, CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE};
        p->status = (uint8_t)cl_vm_load(&p->vm, &cfg, a->image, a->size, &p->hal);
        p->loaded = p->status == CL_LOAD_OK;
        if (p->loaded) {
            resume(i);
        }
    }
}

/* ------------------------------------------------------------------ fatal failures */

/* After a fatal failure the platform issues a security reset (RTF-9, PLT-19). Here the whole chip restarts, because the
 * memory of this partition may be what is wrong. The journal recovers at the start (JNL-22). It doesn't happen during
 * the start itself: an applet that can't start isn't available, so a fault that stays doesn't restart the device over
 * and over by itself. */
static cl_status check(cl_status s)
{
    if (s == CL_FATAL) {
        psa_panic();
    }
    return s;
}

/* ------------------------------------------------------------------ responses */

/* The VM's result in out_vec[1], if the caller gave one. */
static void put_result(const psa_msg_t *msg, cl_result r)
{
    uint8_t b[CARDLANG_TFM_RESULT] = {r.kind, r.category, (uint8_t)r.code, (uint8_t)(r.code >> 8)};
    if (msg->out_size[1] >= sizeof b) {
        psa_write(msg->handle, 1, b, sizeof b);
    }
}

/* The binding's response for a result whose data, if any, the VM wrote at data: the raw envelope (BP-53), or the
 * data and the status word (BP-51). data is resp + 3, where the envelope's head goes before it. */
static psa_status_t respond(const psa_msg_t *msg, const applet *a, cl_result r, uint8_t *data)
{
    uint32_t n = r.kind == CL_RESULT_OK && r.has_count ? r.count : 0;
    if (r.kind == CL_RESULT_NONE) {
        (void)check(CL_FATAL);
    }
    put_result(msg, r);
    if (r.kind == CL_RESULT_MISUSE) {
        return PSA_SUCCESS;                                    /* no response */
    }
    if (a->binding == 2) {
        uint8_t head[3] = {0, 0, 0};
        if (r.kind == CL_RESULT_ERR) {
            head[0] = r.category == 1 ? 1 : 2; head[1] = (uint8_t)(r.code >> 8); head[2] = (uint8_t)r.code;
        } else if (r.kind == CL_RESULT_TRAP) {
            head[0] = 3;
        }
        if (msg->out_size[0] < 3u + n) return PSA_ERROR_BUFFER_TOO_SMALL;
        psa_write(msg->handle, 0, head, 3);
        psa_write(msg->handle, 0, data, n);
        return PSA_SUCCESS;
    }
    uint16_t sw = 0x9000;
    if (r.kind == CL_RESULT_TRAP) sw = 0x6F00;
    else if (r.kind == CL_RESULT_ERR) sw = r.category == 1 ? r.code : (uint16_t)(0x6F00 + r.code);
    uint8_t tail[2] = {(uint8_t)(sw >> 8), (uint8_t)sw};
    if (msg->out_size[0] < n + 2u) return PSA_ERROR_BUFFER_TOO_SMALL;
    psa_write(msg->handle, 0, data, n);
    psa_write(msg->handle, 0, tail, 2);
    return PSA_SUCCESS;
}

/* ------------------------------------------------------------------ the calls */

static psa_status_t ping(const psa_msg_t *msg)
{
    uint8_t buf[64];
    size_t n;

    if (msg->out_size[0] < sizeof CARDLANG_TFM_HELLO - 1u + msg->in_size[0] || msg->in_size[0] > sizeof buf) {
        return PSA_ERROR_BUFFER_TOO_SMALL;
    }
    n = psa_read(msg->handle, 0, buf, sizeof buf);
    psa_write(msg->handle, 0, CARDLANG_TFM_HELLO, sizeof CARDLANG_TFM_HELLO - 1u);
    psa_write(msg->handle, 0, buf, n);
    return PSA_SUCCESS;
}

#ifdef CL_TFM_TEST_HOOKS
static void restart(void *ctx)
{
    cl_tfm_store_restart((cl_tfm_store *)ctx);
}

/* New storage with one application of 4096 bytes, the check, then the applets again, on new storage. */
static psa_status_t hal_check(const psa_msg_t *msg)
{
    static const uint32_t sizes[1] = {4096};
    static char report[CARDLANG_TFM_MAX_MSG];
    cl_hal *hal = &apps[0].hal;
    cl_hal_check_target t = {hal, restart, &store};
    uint32_t n = 0;

    if (cl_tfm_store_erase(&store) == CL_OK && cl_tfm_store_open(&store, sizes, 1) == CL_OK
        && cl_tfm_hal_init(hal, &store, 0) == CL_OK) {
        n = cl_hal_check(&t, report, sizeof report);
    }
    start_applets(true);
    if (n == 0 || msg->out_size[0] < n) {
        return PSA_ERROR_GENERIC_ERROR;
    }
    psa_write(msg->handle, 0, report, n);
    return PSA_SUCCESS;
}

/* The partition's stack, which TF-M's generated code defines. At the start, what lies below the current frame is
 * filled with a pattern; the lowest byte that no longer holds it is the deepest the stack has been. */
extern uint8_t tfm_sp_cardlang_stack[];
#define STACK_SIZE 0x2000u           /* stack_size in cardlang_partition.yaml */
#define STACK_FILL 0xA5u

static void __attribute__((noinline)) stack_fill(void)
{
    volatile uint8_t *p = tfm_sp_cardlang_stack;
    uint8_t *end = (uint8_t *)__builtin_frame_address(0) - 64;

    while (p < end) {
        *p++ = STACK_FILL;
    }
}

static psa_status_t stack_used(const psa_msg_t *msg)
{
    uint32_t v[2] = {STACK_SIZE, STACK_SIZE};                  /* the target is little-endian */

    while (v[1] > 0 && tfm_sp_cardlang_stack[STACK_SIZE - v[1]] == STACK_FILL) {
        v[1]--;
    }
    psa_write(msg->handle, 0, v, sizeof v);
    return PSA_SUCCESS;
}
#endif

static psa_status_t applet_list(const psa_msg_t *msg)
{
    for (uint32_t i = 0; i < app_count; i++) {
        const cardlang_applet *a = &table[i];
        const applet *p = &apps[i];
        uint8_t len = (uint8_t)strlen(a->name), head[2] = {p->loaded ? p->binding : 0, CARDLANG_TFM_NOT_LOADED};
        if (p->loaded) {
            head[1] = p->vm.state == CL_STATE_NOT_INSTALLED ? CARDLANG_TFM_NOT_INSTALLED : CARDLANG_TFM_INSTALLED;
        } else if (p->other_data) {
            head[1] = CARDLANG_TFM_OTHER_DATA;
        }
        psa_write(msg->handle, 0, head, sizeof head);
        psa_write(msg->handle, 0, a->sha256, 32);
        psa_write(msg->handle, 0, &len, 1);
        psa_write(msg->handle, 0, a->name, len);
    }
    return PSA_SUCCESS;
}

#ifdef CL_TFM_TEST_HOOKS
/* Load an image into RAM, a part at a time. The applets that run meanwhile are dropped at the next start, so the part
 * of an image a loaded applet runs from never changes under it: the first part stops it. */
static psa_status_t load_part(const psa_msg_t *msg)
{
    uint32_t n = (uint32_t)psa_read(msg->handle, 0, req, sizeof req), off;

    if (n < 4 || (off = le32(req)) > LOAD_MAX || n - 4 > LOAD_MAX - off) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    if (table != cardlang_applets) {
        app_count = 0;
    }
    memcpy(load_image + off, req + 4, n - 4);
    return PSA_SUCCESS;
}

static psa_status_t load_start(const psa_msg_t *msg)
{
    uint32_t n = (uint32_t)psa_read(msg->handle, 0, req, sizeof req);

    if ((n != 4 && n != 5) || le32(req) > LOAD_MAX) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    load_entry.size = le32(req);
    table = &load_entry;
    start_applets(n == 4 || req[4] != 1);
    psa_write(msg->handle, 0, &apps[0].status, 1);
    return PSA_SUCCESS;
}
#endif

/* Install an applet that isn't installed. The install record comes last, so a power cut before it leaves the applet not
 * installed, whatever else was stored, and the next install starts over. */
static psa_status_t install(const psa_msg_t *msg, applet *a, uint8_t *data)
{
    uint8_t id[CL_TFM_IDENTITY];
    cl_result r;

    if (!identity((uint32_t)(a - apps), id)) {
        return PSA_ERROR_GENERIC_ERROR;
    }
    if (check(cl_tfm_hal_clear(&a->hal)) != CL_OK) {
        return PSA_ERROR_STORAGE_FAILURE;
    }
    r = cl_vm_install(&a->vm);
    if (r.kind == CL_RESULT_OK) {
        if (check(cl_tfm_install_write(&a->hal, id)) == CL_OK) {
            return respond(msg, a, r, data);
        }
        a->vm.state = CL_STATE_NOT_INSTALLED;
        (void)check(cl_tfm_hal_clear(&a->hal));
        return PSA_ERROR_STORAGE_FAILURE;
    }
    if (r.kind != CL_RESULT_NONE) {
        (void)check(cl_tfm_hal_clear(&a->hal));                /* BP-55 */
    }
    return respond(msg, a, r, data);
}

/* A security reset (RTF-9): as a session end, for every applet. */
static psa_status_t reset_all(void)
{
    for (uint32_t i = 0; i < app_count; i++) {
        if (apps[i].loaded) {
            cl_vm_security_reset(&apps[i].vm);
            cl_tfm_hal_wipe(&apps[i].hal);
        }
    }
    return PSA_SUCCESS;
}

static psa_status_t call_applet(const psa_msg_t *msg, applet *a, uint32_t n)
{
    cl_result r = {0};
    uint8_t *data = resp + 3;

    switch (msg->type) {
    case CARDLANG_TFM_INSTALL:
        return a->vm.state == CL_STATE_NOT_INSTALLED ? install(msg, a, data) : PSA_ERROR_ALREADY_EXISTS;
    case CARDLANG_TFM_SESSION_START:
        a->deselected = false;
        return respond(msg, a, cl_vm_session_start(&a->vm), data);
    case CARDLANG_TFM_SESSION_END:
        cl_vm_session_end(&a->vm);
        return PSA_SUCCESS;
    case CARDLANG_TFM_DESELECT:                                /* BP-56 */
        cl_vm_session_end(&a->vm);
        a->deselected = true;
        return PSA_SUCCESS;
    case CARDLANG_TFM_SELECT:
        if (a->deselected) {                                   /* the first SELECT after a deselection (BP-56) */
            a->deselected = false;
            r = cl_vm_session_start(&a->vm);
            if (r.kind != CL_RESULT_OK) return respond(msg, a, r, data);
        }
        return respond(msg, a, cl_vm_select(&a->vm, data, SELECT_CAP), data);
    case CARDLANG_TFM_COMMAND: {
        if (n < 3) return PSA_ERROR_INVALID_ARGUMENT;
        uint32_t cap = (uint32_t)req[1] | ((uint32_t)req[2] << 8);
        if (cap > CARDLANG_TFM_MAX_MSG) return PSA_ERROR_INVALID_ARGUMENT;
        return respond(msg, a, cl_vm_command(&a->vm, req + 3, n - 3, data, cap), data);
    }
#ifdef CL_TFM_TEST_HOOKS
    case CARDLANG_TFM_SEED:
        return cl_hal_test_seed(&a->hal, req + 1, n - 1) == CL_OK ? PSA_SUCCESS : PSA_ERROR_INVALID_ARGUMENT;
    case CARDLANG_TFM_INTERRUPT:
        if (n < 5) return PSA_ERROR_INVALID_ARGUMENT;
        (void)cl_hal_test_interrupt_commit(&a->hal, le32(req + 1));
        return PSA_SUCCESS;
    case CARDLANG_TFM_BUDGET: {
        uint8_t b[4];
        uint32_t used = a->vm.budget_cfg - a->vm.budget;
        b[0] = (uint8_t)used; b[1] = (uint8_t)(used >> 8); b[2] = (uint8_t)(used >> 16); b[3] = (uint8_t)(used >> 24);
        psa_write(msg->handle, 0, b, 4);
        return PSA_SUCCESS;
    }
#endif
    default:
        return PSA_ERROR_NOT_SUPPORTED;
    }
}

/* One call to an applet. What it left in the buffers is gone before another applet runs. */
static psa_status_t serve_applet(const psa_msg_t *msg)
{
    uint32_t n = (uint32_t)psa_read(msg->handle, 0, req, sizeof req);
    psa_status_t status = PSA_ERROR_DOES_NOT_EXIST;
    bool down = store.down;

    if (n >= 1 && req[0] < app_count && apps[req[0]].loaded) {
        applet *a = &apps[req[0]];
        status = call_applet(msg, a, n);
        if (store.down && !down) {                             /* a failure the VM had no result for */
            (void)check(CL_FATAL);
        }
        cl_tfm_hal_wipe(&a->hal);
    }
    memset(req, 0, sizeof req);
    memset(resp, 0, sizeof resp);
    return status;
}

static psa_status_t serve(const psa_msg_t *msg)
{
    switch (msg->type) {
    case CARDLANG_TFM_PING:
        return ping(msg);
    case CARDLANG_TFM_APPLETS:
        return applet_list(msg);
    case CARDLANG_TFM_RESET:
        return reset_all();
    case CARDLANG_TFM_INSTALL: case CARDLANG_TFM_SESSION_START: case CARDLANG_TFM_SESSION_END:
    case CARDLANG_TFM_COMMAND: case CARDLANG_TFM_SELECT: case CARDLANG_TFM_DESELECT:
        return serve_applet(msg);
#ifdef CL_TFM_TEST_HOOKS
    case CARDLANG_TFM_SEED: case CARDLANG_TFM_INTERRUPT: case CARDLANG_TFM_BUDGET:
        return serve_applet(msg);
    case CARDLANG_TFM_HAL_CHECK:
        return hal_check(msg);
    case CARDLANG_TFM_STACK:
        return stack_used(msg);
    case CARDLANG_TFM_LOAD:
        return load_part(msg);
    case CARDLANG_TFM_START:
        return load_start(msg);
#endif
    default:
        return PSA_ERROR_NOT_SUPPORTED;
    }
}

void cardlang_partition_main(void)
{
    psa_msg_t msg;

#ifdef CL_TFM_TEST_HOOKS
    stack_fill();
#endif
    start_applets(false);
    for (;;) {
        psa_signal_t signals = psa_wait(PSA_WAIT_ANY, PSA_BLOCK);
        if (signals & CARDLANG_SERVICE_SIGNAL) {
            if (psa_get(CARDLANG_SERVICE_SIGNAL, &msg) == PSA_SUCCESS) {
                psa_reply(msg.handle, serve(&msg));
            }
        }
    }
}
