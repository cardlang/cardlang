/*
 * vm.c - the CardLang VM's entry points (cl_vm.h, VEX-45), the budget (VEX-42), and HAL statuses as traps.
 *
 * The loader is in image.c, the interpreter in interpreter.c, and the memory in memory.c.
 */
#include <string.h>

#include "image.h"
#include "interpreter.h"
#include "vm_internal.h"

/* The budget charges one unit for every started block of this many bytes (BC-35). */
#define BLOCK_SIZE 16u

/* The argument cells of the entries that have some: on_select's response, and the command's request and response. */
enum {
	SELECT_CELLS = 2,
	COMMAND_CELLS = 4
};

uint32_t cl_blocks(uint32_t bytes)
{
	return (bytes + BLOCK_SIZE - 1u) / BLOCK_SIZE;
}

int cl_hal_trap(cl_status status)
{
	if (status == CL_OK) {
		return 0;
	}
	if (status == CL_TXN_CAPACITY) {
		return CL_TRAP_TXN_CAPACITY;
	}
	if (status == CL_COMMIT_FAILED) {
		return CL_TRAP_COMMIT;
	}
	if (status == CL_FATAL) {
		return CL_TRAP_POWER_LOSS;
	}
	return CL_TRAP_VM;
}

static cl_result result_of_kind(cl_result_kind kind)
{
	cl_result result = {0};
	result.kind = kind;
	return result;
}

/* Runs a lifecycle handler, which has no arguments. A handler that the program doesn't have succeeds. */
static cl_result run_handler(cl_vm *vm, int entry)
{
	if (vm->entry[entry] == CL_NO_ENTRY) {
		return result_of_kind(CL_RESULT_OK);
	}
	return cl_run(vm, vm->entry[entry], NULL, 0);
}

cl_result cl_vm_install(cl_vm *vm)
{
	if (vm->state != CL_STATE_NOT_INSTALLED) {
		return result_of_kind(CL_RESULT_MISUSE);
	}
	vm->state = CL_STATE_NO_SESSION;
	cl_result result = run_handler(vm, CL_ENTRY_INSTALL);
	if (result.kind != CL_RESULT_OK) {
		/* An installation that failed leaves nothing installed (BP-55). */
		vm->state = CL_STATE_NOT_INSTALLED;
	}
	return result;
}

cl_result cl_vm_resume(cl_vm *vm)
{
	if (vm->state != CL_STATE_NOT_INSTALLED) {
		return result_of_kind(CL_RESULT_MISUSE);
	}
	vm->state = CL_STATE_NO_SESSION;
	return result_of_kind(CL_RESULT_OK);
}

static void end_session(cl_vm *vm)
{
	memset(vm->session, 0, vm->session_size);
	/* Dropping keys can't fail in a way that the session's end could report. */
	(void)cl_hal_keys_drop(vm->hal, CL_STORAGE_VOLATILE);
	cl_natives_drop_session(vm);
}

cl_result cl_vm_session_start(cl_vm *vm)
{
	if (vm->state == CL_STATE_NOT_INSTALLED) {
		return result_of_kind(CL_RESULT_MISUSE);
	}
	end_session(vm);
	vm->state = CL_STATE_IN_SESSION;
	cl_result result = run_handler(vm, CL_ENTRY_SESSION_START);
	if (result.kind != CL_RESULT_OK) {
		/* The application is unavailable until the next session (BP-55). */
		vm->state = CL_STATE_UNAVAILABLE;
	}
	return result;
}

void cl_vm_session_end(cl_vm *vm)
{
	if (vm->state == CL_STATE_NOT_INSTALLED) {
		return;
	}
	end_session(vm);
	vm->state = CL_STATE_NO_SESSION;
}

void cl_vm_security_reset(cl_vm *vm)
{
	cl_vm_session_end(vm);
}

cl_result cl_vm_select(cl_vm *vm, uint8_t *resp, uint32_t cap)
{
	if (vm->entry[CL_ENTRY_SELECT] == CL_NO_ENTRY) {
		return result_of_kind(CL_RESULT_OK);
	}
	vm->response = resp;
	vm->response_cap = cap;
	uint32_t cells[SELECT_CELLS] = {CL_ADDR(CL_R_RESPONSE, 0), cap};
	cl_result result = cl_run(vm, vm->entry[CL_ENTRY_SELECT], cells, SELECT_CELLS);
	vm->response = NULL;
	vm->response_cap = 0;
	return result;
}

cl_result cl_vm_command(cl_vm *vm, const uint8_t *req, uint32_t len, uint8_t *resp, uint32_t cap)
{
	if (vm->state == CL_STATE_NOT_INSTALLED || vm->state == CL_STATE_NO_SESSION) {
		return result_of_kind(CL_RESULT_MISUSE);
	}
	if (vm->state == CL_STATE_UNAVAILABLE) {
		/* A trap with no kind (BP-55). */
		return result_of_kind(CL_RESULT_TRAP);
	}
	vm->request = req;
	vm->request_len = len;
	vm->response = resp;
	vm->response_cap = cap;
	uint32_t cells[COMMAND_CELLS] = {CL_ADDR(CL_R_REQUEST, 0), len, CL_ADDR(CL_R_RESPONSE, 0), cap};
	cl_result result = cl_run(vm, vm->entry[CL_ENTRY_COMMAND], cells, COMMAND_CELLS);

	/* The command's operations and keys end with it (VEX-48, BP-14). */
	cl_natives_end_command(vm);
	(void)cl_hal_keys_drop(vm->hal, CL_STORAGE_COMMAND);
	vm->request = NULL;
	vm->response = NULL;
	vm->request_len = 0;
	vm->response_cap = 0;
	if (result.kind == CL_RESULT_OK && result.has_count && result.count > cap) {
		/* A count beyond the response is a trap (HEP-9). */
		result.kind = CL_RESULT_TRAP;
		result.code = CL_TRAP_RESPONSE_COUNT;
		result.has_count = false;
	}
	return result;
}
