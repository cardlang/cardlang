/*
 * natives_keys.c - card.key (BP-18 to BP-25): the checks of the profile in the order of BP-8, then the HAL's call.
 */
#include "identifiers.h"
#include "native_catalog.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

/* A KeySpec, as the VM lays structs out: the KeyType's ordinal, then the KeyStorage's (BP-18). */
enum {
	SPEC_TYPE = 0,
	SPEC_STORAGE = 1,
	SPEC_SIZE = 2
};

/* The sizes of keys and public points, in bytes (BP-21, BP-22). */
#define AES128_KEY_SIZE   16U
#define AES256_KEY_SIZE   32U
#define P256_PRIVATE_SIZE 32U
#define P256_PUBLIC_SIZE  65U /* uncompressed: 0x04, then x and y */
#define HMAC256_KEY_SIZE  32U

/* card.key.generate, or card.key.import from material. */
static int create_key(cl_vm *vm, uint32_t id, uint32_t spec_address, bool generate, cl_view material)
{
	static const uint8_t key_sizes[] = {
		[CL_KEY_AES128] = AES128_KEY_SIZE,
		[CL_KEY_AES256] = AES256_KEY_SIZE,
		[CL_KEY_EC_P256_PRIVATE] = P256_PRIVATE_SIZE,
		[CL_KEY_EC_P256_PUBLIC] = P256_PUBLIC_SIZE,
		[CL_KEY_HMAC256] = HMAC256_KEY_SIZE,
	};
	uint8_t spec[SPEC_SIZE];
	TRY(cl_read(vm, spec_address, spec, SPEC_SIZE));
	if (spec[SPEC_TYPE] > CL_KEY_HMAC256 || spec[SPEC_STORAGE] > CL_STORAGE_COMMAND) {
		/* The compiler makes only valid ordinals. */
		return CL_TRAP_VM;
	}
	cl_key_type type = (cl_key_type)spec[SPEC_TYPE];
	cl_key_storage storage = (cl_key_storage)spec[SPEC_STORAGE];

	if (cl_is_id_in_use(vm, id)) {
		return cl_error(CL_ERR_ALREADY_EXISTS);
	}
	if (generate && type == CL_KEY_EC_P256_PUBLIC) {
		return cl_error(CL_ERR_UNSUPPORTED);
	}
	if (id == 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	if (generate) {
		return cl_status_result(cl_hal_key_generate(vm->hal, id, type, storage));
	}
	if (material.length != key_sizes[type]) {
		return cl_error(CL_ERR_MALFORMED);
	}
	cl_input_view input;
	input.view = material;
	TRY(cl_open_input(vm, &input));
	return cl_status_result(cl_hal_key_import(vm->hal, id, type, storage, &input.descriptor));
}

static int generate_key(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	uint32_t spec_address = cl_take_scalar(arguments);
	cl_view no_material = {0, 0};
	return create_key(vm, id, spec_address, true, no_material);
}

static int import_key(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	uint32_t spec_address = cl_take_scalar(arguments);
	cl_view material = cl_take_view(arguments);
	return create_key(vm, id, spec_address, false, material);
}

static int export_public_key(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t id = cl_take_scalar(arguments);
	cl_output_view point;
	point.view = cl_take_view(arguments);
	cl_key_type type;
	TRY(cl_require_key(vm, id, CL_KEY_TYPES_ANY, &type));
	if ((CL_KEY_TYPES_EC & (1U << type)) == 0) {
		return cl_error(CL_ERR_WRONG_RESOURCE);
	}
	if (point.view.length < P256_PUBLIC_SIZE) {
		return cl_error(CL_ERR_CAPACITY);
	}
	TRY(cl_open_output(vm, P256_PUBLIC_SIZE, &point));
	return cl_close_output(vm, &point, cl_hal_key_export_public(vm->hal, id, &point.descriptor, result));
}

static int delete_key(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	TRY(cl_require_key(vm, id, CL_KEY_TYPES_ANY, NULL));
	return cl_status_result(cl_hal_key_delete(vm->hal, id));
}

int cl_natives_keys(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result)
{
	cl_arguments arguments = {cells, 0};
	switch (number) {
	case CL_NATIVE_KEY_GENERATE:
		return generate_key(vm, &arguments);
	case CL_NATIVE_KEY_IMPORT:
		return import_key(vm, &arguments);
	case CL_NATIVE_KEY_EXPORT_PUBLIC:
		return export_public_key(vm, &arguments, result);
	case CL_NATIVE_KEY_DELETE:
		return delete_key(vm, &arguments);
	default:
		return CL_TRAP_VM;
	}
}
