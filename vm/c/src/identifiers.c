/*
 * identifiers.c - the identifier space and the table of operations (identifiers.h).
 */
#include "identifiers.h"

#include <string.h>

#ifdef CL_TEST_CATALOG
#include "cl_hal_test.h"
#endif

int cl_find_operation(const cl_vm *vm, uint32_t id)
{
	for (int slot = 0; slot < (int)CL_OP_SLOTS; slot++) {
		if (vm->operations[slot].used && vm->operations[slot].id == id) {
			return slot;
		}
	}
	return -1;
}

static bool resource_exists(cl_vm *vm, uint32_t id)
{
#ifdef CL_TEST_CATALOG
	uint32_t kind;
	uint32_t value;
	return cl_hal_test_resource_get(vm->hal, id, &kind, &value) == CL_OK;
#else
	(void)vm;
	(void)id;
	return false;
#endif
}

static bool key_exists(cl_vm *vm, uint32_t id)
{
	cl_key_type type;
	cl_key_storage storage;
	return cl_hal_key_info(vm->hal, id, &type, &storage) == CL_OK;
}

bool cl_is_id_in_use(cl_vm *vm, uint32_t id)
{
	return key_exists(vm, id) || cl_find_operation(vm, id) >= 0 || resource_exists(vm, id);
}

int cl_require_key(cl_vm *vm, uint32_t id, uint32_t allowed, cl_key_type *type)
{
	cl_key_type found;
	cl_key_storage storage;
	if (cl_hal_key_info(vm->hal, id, &found, &storage) != CL_OK) {
		bool is_other = cl_find_operation(vm, id) >= 0 || resource_exists(vm, id);
		return cl_error(is_other ? CL_ERR_WRONG_RESOURCE : CL_ERR_NOT_FOUND);
	}
	if ((allowed & (1U << found)) == 0) {
		return cl_error(CL_ERR_WRONG_RESOURCE);
	}
	if (type != NULL) {
		*type = found;
	}
	return 0;
}

int cl_require_operation(cl_vm *vm, uint32_t id, int *slot)
{
	*slot = cl_find_operation(vm, id);
	if (*slot >= 0) {
		return 0;
	}
	bool is_other = resource_exists(vm, id) || key_exists(vm, id);
	return cl_error(is_other ? CL_ERR_WRONG_RESOURCE : CL_ERR_NOT_FOUND);
}

void *cl_operation_context(cl_vm *vm, int slot)
{
	return vm->operation_area + (uint32_t)slot * CL_HAL_OP_CTX_SIZE;
}

void cl_drop_operation(cl_vm *vm, int slot)
{
	/* The operation is gone either way. */
	(void)cl_hal_op_abort(vm->hal, cl_operation_context(vm, slot));
	memset(&vm->operations[slot], 0, sizeof vm->operations[slot]);
}

/* Drops the operations whose lifetime is the command (VEX-48). */
void cl_natives_end_command(cl_vm *vm)
{
	for (int slot = 0; slot < (int)CL_OP_SLOTS; slot++) {
		if (vm->operations[slot].used && vm->operations[slot].lifetime == CL_LIFETIME_COMMAND) {
			cl_drop_operation(vm, slot);
		}
	}
}

void cl_natives_drop_session(cl_vm *vm)
{
	for (int slot = 0; slot < (int)CL_OP_SLOTS; slot++) {
		if (vm->operations[slot].used) {
			cl_drop_operation(vm, slot);
		}
	}
}
