/*
 * natives_multi_part.c - multi-part cryptography (BP-31) and randomness (BP-32). An operation has a slot in the VM's
 * table (identifiers.h) from its begin to its finish, or until its lifetime ends.
 */
#include <string.h>

#include "identifiers.h"
#include "native_catalog.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

/* The sizes of the results, in bytes (BP-29). */
#define SHA256_SIZE          32U
#define ECDSA_SIGNATURE_SIZE 64U

/* The checks in the order of BP-8, then a free slot, then the HAL's begin. */
static int begin(cl_vm *vm, uint32_t id, cl_op_purpose purpose, uint32_t key, uint32_t algorithm, uint32_t lifetime)
{
	static const uint32_t key_types[] = {
		[CL_OP_DIGEST] = 0,
		[CL_OP_MAC] = CL_KEY_TYPES_HMAC,
		[CL_OP_SIGN] = CL_KEY_TYPES_EC_PRIVATE,
		[CL_OP_VERIFY] = CL_KEY_TYPES_EC,
	};
	int key_error = 0;
	if (purpose != CL_OP_DIGEST) {
		key_error = cl_require_key(vm, key, key_types[purpose], NULL);
		if (key_error == cl_error(CL_ERR_NOT_FOUND)) {
			return key_error;
		}
	}
	if (cl_is_id_in_use(vm, id)) {
		return cl_error(CL_ERR_ALREADY_EXISTS);
	}
	if (key_error != 0) {
		return key_error;
	}
	if (id == 0) {
		return cl_error(CL_ERR_MALFORMED);
	}

	int slot = -1;
	for (int i = 0; i < (int)CL_OP_SLOTS; i++) {
		if (!vm->operations[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		return cl_error(CL_ERR_CAPACITY);
	}
	TRY(cl_status_result(cl_hal_op_begin(vm->hal, cl_operation_context(vm, slot), purpose, key, algorithm)));
	vm->operations[slot].used = 1;
	vm->operations[slot].id = id;
	vm->operations[slot].purpose = (uint8_t)purpose;
	vm->operations[slot].lifetime = (uint8_t)lifetime;
	return 0;
}

static int begin_digest(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	uint32_t algorithm = cl_take_scalar(arguments);
	uint32_t lifetime = cl_take_scalar(arguments);
	return begin(vm, id, CL_OP_DIGEST, 0, algorithm, lifetime);
}

/* The purpose of the operation that begin_mac, begin_sign or begin_verify begins. */
static cl_op_purpose purpose_of(uint16_t number)
{
	if (number == CL_NATIVE_BEGIN_MAC) {
		return CL_OP_MAC;
	}
	if (number == CL_NATIVE_BEGIN_SIGN) {
		return CL_OP_SIGN;
	}
	return CL_OP_VERIFY;
}

/* card.crypto.begin_mac, begin_sign or begin_verify, which take a key. */
static int begin_with_key(cl_vm *vm, cl_arguments *arguments, uint16_t number)
{
	cl_op_purpose purpose = purpose_of(number);
	uint32_t id = cl_take_scalar(arguments);
	uint32_t key = cl_take_scalar(arguments);
	uint32_t algorithm = cl_take_scalar(arguments);
	uint32_t lifetime = cl_take_scalar(arguments);
	return begin(vm, id, purpose, key, algorithm, lifetime);
}

static int update(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	cl_input_view data;
	data.view = cl_take_view(arguments);
	int slot;
	TRY(cl_require_operation(vm, id, &slot));
	TRY(cl_open_input(vm, &data));
	return cl_status_result(cl_hal_op_update(vm->hal, cl_operation_context(vm, slot), &data.descriptor));
}

/* card.crypto.finish of a digest, a MAC or a signature. */
static int finish(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t id = cl_take_scalar(arguments);
	cl_output_view finished;
	finished.view = cl_take_view(arguments);
	int slot;
	TRY(cl_require_operation(vm, id, &slot));
	if (vm->operations[slot].purpose == CL_OP_VERIFY) {
		return cl_error(CL_ERR_INVALID_STATE);
	}
	uint32_t expected = vm->operations[slot].purpose == CL_OP_SIGN ? ECDSA_SIGNATURE_SIZE : SHA256_SIZE;
	TRY(cl_open_output(vm, expected, &finished));
	cl_status status = cl_hal_op_finish(vm->hal, cl_operation_context(vm, slot), &finished.descriptor, result);
	TRY(cl_close_output(vm, &finished, status));
	/* The finish erased the context (HAL-26). */
	memset(&vm->operations[slot], 0, sizeof vm->operations[slot]);
	return 0;
}

static int finish_verify(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t id = cl_take_scalar(arguments);
	cl_input_view signature;
	signature.view = cl_take_view(arguments);
	int slot;
	bool valid = false;
	TRY(cl_require_operation(vm, id, &slot));
	if (vm->operations[slot].purpose != CL_OP_VERIFY) {
		return cl_error(CL_ERR_INVALID_STATE);
	}
	TRY(cl_open_input(vm, &signature));
	TRY(cl_status_result(
		cl_hal_op_finish_verify(vm->hal, cl_operation_context(vm, slot), &signature.descriptor, &valid)));
	/* The finish erased the context (HAL-26). */
	memset(&vm->operations[slot], 0, sizeof vm->operations[slot]);
	*result = valid;
	return 0;
}

static int cancel(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	int slot;
	TRY(cl_require_operation(vm, id, &slot));
	cl_drop_operation(vm, slot);
	return 0;
}

static int random_fill(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	cl_output_view bytes;
	bytes.view = cl_take_view(arguments);
	TRY(cl_open_output(vm, bytes.view.length, &bytes));
	TRY(cl_close_output(vm, &bytes, cl_hal_random(vm->hal, &bytes.descriptor)));
	*result = bytes.view.length;
	return 0;
}

int cl_natives_multi_part(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result)
{
	cl_arguments arguments = {cells, 0};
	switch (number) {
	case CL_NATIVE_BEGIN_DIGEST:
		return begin_digest(vm, &arguments);
	case CL_NATIVE_BEGIN_MAC:
	case CL_NATIVE_BEGIN_SIGN:
	case CL_NATIVE_BEGIN_VERIFY:
		return begin_with_key(vm, &arguments, number);
	case CL_NATIVE_UPDATE:
		return update(vm, &arguments);
	case CL_NATIVE_FINISH:
		return finish(vm, &arguments, result);
	case CL_NATIVE_FINISH_VERIFY:
		return finish_verify(vm, &arguments, result);
	case CL_NATIVE_CANCEL:
		return cancel(vm, &arguments);
	case CL_NATIVE_RANDOM_FILL:
		return random_fill(vm, &arguments, result);
	default:
		return CL_TRAP_VM;
	}
}
