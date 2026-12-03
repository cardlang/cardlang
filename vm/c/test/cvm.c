/*
 * cvm.c - the shared library through which the test harness drives the C VM, through cffi.
 *
 * It plays the platform, as src/cardlang/pyvm/card.py does for the Python VM: it owns the image copy, the SESSION and
 * STACK areas and the host HAL, creates and deletes the partition, and tracks deselection (BP-56). The interface
 * uses only plain C types, so cffi's ABI mode can call it without a compiler. The declarations it exports are
 * repeated, for cffi, in src/cardlang/harness/cvm_backend.py.
 */
#include <stdlib.h>
#include <string.h>
#include "cl_vm.h"
#include "hal_host.h"

#if defined(_WIN32)
#define CVM_API __declspec(dllexport)
#else
#define CVM_API __attribute__((visibility("default")))
#endif

typedef struct cvm {
    cl_vm vm;
    cl_hal *hal;
    uint8_t *image, *session, *stack, *ops;
    uint32_t image_size, persistent_size;
    cl_config cfg;
    bool deselected;
} cvm;

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

CVM_API uint32_t cvm_context_size(void) { return (uint32_t)sizeof(cl_vm); }
CVM_API uint32_t cvm_op_context_size(void) { return cl_host_op_size(); }      /* the HAL's, not the VM's */

CVM_API void cvm_free(cvm *c) {
    if (c == NULL) return;
    free(c->hal); free(c->image); free(c->session); free(c->stack); free(c->ops); free(c);
}

static cvm *make(const uint8_t *image, uint32_t size, uint32_t budget, int binding, int *load_status, bool journal);

CVM_API cvm *cvm_new(const uint8_t *image, uint32_t size, uint32_t budget, int binding, int *load_status) {
    return make(image, size, budget, binding, load_status, false);
}

/* The same, with the HAL's storage in the journal on a simulated flash (vm/journal.md): the backend `cvmj`. */
CVM_API cvm *cvm_new_journal(const uint8_t *image, uint32_t size, uint32_t budget, int binding, int *load_status) {
    return make(image, size, budget, binding, load_status, true);
}

static cvm *make(const uint8_t *image, uint32_t size, uint32_t budget, int binding, int *load_status, bool journal) {
    *load_status = CL_LOAD_FORMAT;
    if (size < CL_IMAGE_HEADER) return NULL;
    cvm *c = calloc(1, sizeof *c);
    if (c == NULL) return NULL;
    uint32_t session = le32(image + 16), stack = le32(image + 20);
    c->image_size = size; c->persistent_size = le32(image + 12);
    c->hal = malloc(sizeof *c->hal);
    c->image = malloc(size);
    c->session = calloc(session ? session : 1, 1);
    c->stack = calloc(stack ? stack : 1, 1);
    c->ops = malloc(CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE);                 /* malloc aligns for any type (HAL-27) */
    if (!c->hal || !c->image || !c->session || !c->stack || !c->ops) { cvm_free(c); return NULL; }
    memcpy(c->image, image, size);
    if (!cl_host_hal_init(c->hal)) { cvm_free(c); return NULL; }
    if (journal) cl_host_use_journal(c->hal);
    c->cfg = (cl_config){c->session, session, c->stack, stack, budget, (uint8_t)binding, true,
                         c->ops, CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE};
    *load_status = (int)cl_vm_load(&c->vm, &c->cfg, c->image, size, c->hal);
    if (*load_status != CL_LOAD_OK) { cvm_free(c); return NULL; }
    return c;
}

CVM_API void cvm_install(cvm *c, cl_result *out) {
    cl_host_create_partition(c->hal, c->persistent_size);
    *out = cl_vm_install(&c->vm);
    if (out->kind != CL_RESULT_OK) cl_host_delete_partition(c->hal);       /* BP-55 */
}

/* With the journal, a session start is a power-on: the HAL recovers its storage and keys from the flash. */
CVM_API void cvm_session_start(cvm *c, cl_result *out) {
    c->deselected = false;
    cl_host_restart(c->hal);
    *out = cl_vm_session_start(&c->vm);
}
CVM_API void cvm_session_end(cvm *c) { cl_vm_session_end(&c->vm); }
CVM_API void cvm_reset(cvm *c) { cl_vm_security_reset(&c->vm); }
CVM_API void cvm_deselect(cvm *c) { cl_vm_session_end(&c->vm); c->deselected = true; }      /* BP-56 */

/* The device restarts: the RAM holds garbage, the HAL has only its storage and persistent keys, and an installed
 * application is loaded again and resumed (VEX-43). */
CVM_API void cvm_restart(cvm *c, cl_result *out) {
    bool installed = c->vm.state != CL_STATE_NOT_INSTALLED;
    memset(&c->vm, 0xA5, sizeof c->vm);
    memset(c->session, 0xA5, c->cfg.session_size);
    memset(c->stack, 0xA5, c->cfg.stack_size);
    memset(c->ops, 0xA5, c->cfg.ops_size);
    c->deselected = false;
    (void)cl_hal_keys_drop(c->hal, CL_STORAGE_VOLATILE);
    (void)cl_hal_keys_drop(c->hal, CL_STORAGE_COMMAND);
    cl_host_restart(c->hal);
    memset(out, 0, sizeof *out);
    if (cl_vm_load(&c->vm, &c->cfg, c->image, c->image_size, c->hal) != CL_LOAD_OK) { out->kind = CL_RESULT_MISUSE; return; }
    if (installed) *out = cl_vm_resume(&c->vm);
}
CVM_API void cvm_resume(cvm *c, cl_result *out) { *out = cl_vm_resume(&c->vm); }     /* on its own, for its misuse check */

CVM_API void cvm_select(cvm *c, uint8_t *resp, uint32_t cap, cl_result *out) {
    if (c->deselected) {                                    /* the first SELECT after a deselection (BP-56) */
        c->deselected = false;
        *out = cl_vm_session_start(&c->vm);
        if (out->kind != CL_RESULT_OK) return;
    }
    *out = cl_vm_select(&c->vm, resp, cap);
}

CVM_API void cvm_command(cvm *c, const uint8_t *req, uint32_t len, uint8_t *resp, uint32_t cap, cl_result *out) {
    *out = cl_vm_command(&c->vm, req, len, resp, cap);
}

CVM_API uint32_t cvm_budget_used(cvm *c) { return c->vm.budget_cfg - c->vm.budget; }   /* by the last entry */

CVM_API int cvm_seed(cvm *c, const uint8_t *seed, uint32_t len) { return (int)cl_hal_test_seed(c->hal, seed, len); }
CVM_API void cvm_interrupt_commit(cvm *c, uint32_t n) { (void)cl_hal_test_interrupt_commit(c->hal, n); }

/* ------------------------------------------------------------------ the storage journal (vm/journal.md), for
 * tests/journal_check.py: cardlang.journal.cjournal drives it with the Python flash simulator behind the callbacks. */
#include "cl_journal.h"

CVM_API uint32_t cvmj_size(void) { return (uint32_t)sizeof(cl_journal); }
CVM_API int cvmj_open(cl_journal *j, const cl_flash *f, const cl_journal_layout *l) { return (int)cl_journal_open(j, f, l); }
CVM_API int cvmj_read(cl_journal *j, uint32_t part, uint32_t off, uint8_t *dst, uint32_t n) { return (int)cl_journal_read(j, part, off, dst, n); }
CVM_API int cvmj_update_begin(cl_journal *j, uint32_t part, uint32_t off, uint32_t n) { return (int)cl_journal_update_begin(j, part, off, n); }
CVM_API int cvmj_update_write(cl_journal *j, uint32_t off, const uint8_t *src, uint32_t n) { return (int)cl_journal_update_write(j, off, src, n); }
CVM_API int cvmj_update_end(cl_journal *j) { return (int)cl_journal_update_end(j); }
CVM_API int cvmj_update_abort(cl_journal *j) { return (int)cl_journal_update_abort(j); }
CVM_API int cvmj_txn_begin(cl_journal *j) { return (int)cl_journal_txn_begin(j); }
CVM_API int cvmj_txn_commit(cl_journal *j) { return (int)cl_journal_txn_commit(j); }
CVM_API int cvmj_txn_abort(cl_journal *j) { return (int)cl_journal_txn_abort(j); }
CVM_API int cvmj_checkpoint(cl_journal *j) { return (int)cl_journal_checkpoint(j); }
CVM_API int cvmj_idle(cl_journal *j) { return (int)cl_journal_idle(j); }
CVM_API uint32_t cvmj_atomic_capacity(const cl_journal *j) { return cl_journal_atomic_capacity(j); }
