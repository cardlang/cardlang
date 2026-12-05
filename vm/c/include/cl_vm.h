/*
 * cl_vm.h - the CardLang VM's interface to the platform (vm/execution-model.md VEX-45 to VEX-50).
 *
 * The VM is a library (V-6): the platform's main loop owns the transport and calls these entry points. One
 * context runs one application (V-8). The VM allocates nothing and keeps no global state: everything it keeps is
 * in struct cl_vm (VEX-49), whose size is a compile-time constant (VEX-50). The image is read in place (IMG-12).
 *
 * C11, freestanding-compatible: only <stdbool.h>, <stddef.h> and <stdint.h>.
 */
#ifndef CL_VM_H
#define CL_VM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cl_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Configuration (VEX-8). */

typedef struct {
	/* The SESSION area. */
	uint8_t *session;
	uint32_t session_size;
	/* The STACK area: frames and operand cells. */
	uint8_t *stack;
	uint32_t stack_size;
	/* Instructions per entry (VEX-42). */
	uint32_t budget;
	/* 1 ISO 7816, 2 raw (IMG-4). */
	uint8_t binding;
	/* A test build: the test-only catalog's natives from 0xF000 (V-33). */
	bool test_natives;
	/* The resource area: CL_OP_SLOTS operation contexts (HAL-27). */
	void *ops;
	/* At least CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE, aligned to CL_HAL_OP_CTX_ALIGN. */
	uint32_t ops_size;
} cl_config;

/* Loading (IMG-11). */

typedef enum {
	CL_LOAD_OK = 0,
	/* Magic or format version. */
	CL_LOAD_FORMAT,
	/* Profile or binding. */
	CL_LOAD_PROFILE,
	/* Image size, sections, entries or function table. */
	CL_LOAD_LAYOUT,
	/* SESSION, STACK or the resource area too small. */
	CL_LOAD_AREAS,
	/* PERSISTENT larger than the HAL's partition. */
	CL_LOAD_STORAGE,
	/* A static persistent destination above the atomic capacity. */
	CL_LOAD_ATOMIC,
	/* An imported native the VM does not provide. */
	CL_LOAD_NATIVE
} cl_load_status;

/* Results (VEX-25). */

typedef enum {
	/* Ok; count is the payload, if has_count. */
	CL_RESULT_OK = 0,
	/* Err; category and code. */
	CL_RESULT_ERR,
	/* A trap; code is the cl_trap kind (0 for an unavailable application, BP-55). */
	CL_RESULT_TRAP,
	/* No result: a power loss or an uncontained failure (VEX-43). */
	CL_RESULT_NONE,
	/* The platform called an entry in the wrong lifecycle state. */
	CL_RESULT_MISUSE
} cl_result_kind;

typedef struct {
	/* A cl_result_kind. */
	uint8_t kind;
	/* For Err: 1 application, 2 platform (BC-2). */
	uint8_t category;
	/* For Err: the error code; for a trap: the cl_trap kind. */
	uint16_t code;
	bool has_count;
	uint32_t count;
} cl_result;

/* Trap kinds (RTF-4). */
typedef enum {
	CL_TRAP_NONE = 0,
	CL_TRAP_OVERFLOW,
	CL_TRAP_UNDERFLOW,
	CL_TRAP_DIV_ZERO,
	CL_TRAP_NEGATION,
	CL_TRAP_SHIFT,
	CL_TRAP_BOUNDS,
	CL_TRAP_RESPONSE_COUNT,
	CL_TRAP_TXN_CAPACITY,
	CL_TRAP_COMMIT,
	CL_TRAP_NESTED_TXN,
	CL_TRAP_EXHAUSTED,
	CL_TRAP_VM
} cl_trap;

/* The context (VEX-49). */

/* The bounce buffer (V-22). */
#define CL_BOUNCE   128u
/* Multi-part operations at a time (BP-16). */
#define CL_OP_SLOTS 2u
/* The entry points: command, on_install, on_session_start, on_select. */
#define CL_ENTRIES  4u

/* One entry of the native library's operation table (HAL-26); its context is slot i of the resource area. */
typedef struct {
	uint32_t id;
	uint8_t used;
	uint8_t purpose;
	uint8_t lifetime;
} cl_op;

typedef struct cl_vm {
	const uint8_t *image;
	uint32_t image_size;
	uint32_t code_off;
	uint32_t code_size;
	uint32_t const_off;
	uint32_t const_size;
	uint32_t func_off;
	uint16_t func_count;
	/* The entry points' functions; 0xFFFF if absent. */
	uint16_t entry[CL_ENTRIES];
	uint8_t *session;
	uint32_t session_size;
	uint8_t *stack;
	uint32_t stack_size;
	const uint8_t *request;
	uint32_t request_len;
	uint8_t *response;
	uint32_t response_cap;
	uint32_t pc;
	uint32_t fp;
	uint32_t sp;
	uint16_t out_code;
	uint8_t out_cat;
	uint8_t txn;
	uint8_t atomic;
	uint8_t state;
	uint32_t budget;
	uint32_t budget_cfg;
	cl_hal *hal;
	/* The resource area (HAL-27). */
	uint8_t *operation_area;
	cl_op operations[CL_OP_SLOTS];
	uint8_t bounce[CL_BOUNCE];
} cl_vm;

/* Lifecycle states (VEX-44). */
enum {
	CL_STATE_NOT_INSTALLED = 0,
	CL_STATE_NO_SESSION,
	CL_STATE_IN_SESSION,
	CL_STATE_UNAVAILABLE
};

/* Entry points (VEX-45). */

/* The image's header (IMG-3): its size, and where the 32 bytes of the storage fingerprint are (IMG-14). */
#define CL_IMAGE_HEADER      104u
#define CL_IMAGE_FINGERPRINT 72u

/* Set up the context and check the image's header (IMG-11). The image stays the platform's and is read in place. */
cl_load_status cl_vm_load(cl_vm *vm, const cl_config *config, const uint8_t *image, uint32_t size, cl_hal *hal);

/* The platform has created the application's persistent partition, which reads as zero (HAL-15). On a failed
 * on_install the application is not installed, and the platform deletes the partition (BP-55). */
cl_result cl_vm_install(cl_vm *vm);

/* After cl_vm_load, for an application that the platform's records say is installed, on the storage it left
 * (VEX-43): installed, with no session. Nothing runs. */
cl_result cl_vm_resume(cl_vm *vm);
cl_result cl_vm_session_start(cl_vm *vm);
void cl_vm_session_end(cl_vm *vm);
void cl_vm_security_reset(cl_vm *vm);

/* ISO 7816: run on_select, if declared, with RESPONSE mapped onto resp (BP-50a). */
cl_result cl_vm_select(cl_vm *vm, uint8_t *resp, uint32_t cap);

/* Run the command handler with REQUEST and RESPONSE mapped onto the platform's buffers (VEX-46). */
cl_result cl_vm_command(cl_vm *vm, const uint8_t *req, uint32_t len, uint8_t *resp, uint32_t cap);

#ifdef __cplusplus
}
#endif

#endif /* CL_VM_H */
