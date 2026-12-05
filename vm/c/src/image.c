/*
 * image.c - loading an image (IMG-11), and its function table (image.h).
 */
#include "image.h"

#include <string.h>

#include "byte_order.h"
#include "vm_internal.h"

/* The image's header (IMG-3), and an entry of its function table (IMG-6). */
enum {
	HEADER_MAGIC = 0,
	HEADER_FORMAT = 4,
	HEADER_PROFILE = 6,
	HEADER_BINDING = 7,
	HEADER_IMAGE_SIZE = 8,
	HEADER_PERSISTENT_SIZE = 12,
	HEADER_SESSION_SIZE = 16,
	HEADER_STACK_NEED = 20,
	HEADER_MAX_ATOMIC = 24,
	HEADER_FUNCTION_COUNT = 28,
	HEADER_ENTRIES = 30,
	HEADER_IMPORT_COUNT = 38,
	HEADER_FUNCTIONS_OFFSET = 40,
	HEADER_IMPORTS_OFFSET = 44,
	HEADER_CONST_OFFSET = 48,
	HEADER_CONST_SIZE = 52,
	HEADER_CODE_OFFSET = 56,
	HEADER_CODE_SIZE = 60
};
enum {
	FUNCTION_CODE = 0,
	FUNCTION_FRAME_SIZE = 4,
	FUNCTION_ARGUMENT_COUNT = 8,
	FUNCTION_PAYLOAD = 9,
	FUNCTION_OPERAND_BASE = 10,
	FUNCTION_ENTRY_SIZE = 12
};
#define IMAGE_MAGIC  "CLVM"
#define MAGIC_SIZE   4
#define IMAGE_FORMAT 1u
#define BASE_PROFILE 1u
/* The binding of an image that loads on either binding (IMG-4). */
#define ANY_BINDING  0u
/* The sizes of an import and of an entry, each a 16-bit number. */
#define IMPORT_SIZE  2u
#define ENTRY_SIZE   2u

cl_function cl_read_function(const cl_vm *vm, uint16_t index)
{
	const uint8_t *bytes = vm->image + vm->func_off + FUNCTION_ENTRY_SIZE * index;
	cl_function function = {cl_get_le32(bytes + FUNCTION_CODE), cl_get_le32(bytes + FUNCTION_FRAME_SIZE),
				bytes[FUNCTION_ARGUMENT_COUNT], bytes[FUNCTION_PAYLOAD],
				cl_get_le16(bytes + FUNCTION_OPERAND_BASE)};
	return function;
}

/* The function whose code contains pc: code offsets increase with the index (IMG-11). */
uint16_t cl_function_at(const cl_vm *vm, uint32_t pc)
{
	uint16_t low = 0;
	uint16_t high = (uint16_t)(vm->func_count - 1u);
	while (low < high) {
		uint16_t middle = (uint16_t)((low + high + 1u) >> 1);
		if (cl_read_function(vm, middle).code_offset <= pc) {
			low = middle;
		} else {
			high = (uint16_t)(middle - 1u);
		}
	}
	return low;
}

/* The sections of an image, as its header gives them (IMG-3). */
typedef struct {
	uint16_t function_count;
	uint16_t import_count;
	uint32_t functions_offset;
	uint32_t imports_offset;
	uint32_t const_offset;
	uint32_t const_size;
	uint32_t code_offset;
	uint32_t code_size;
} sections;

static sections read_sections(const uint8_t *image)
{
	sections found = {
		.function_count = cl_get_le16(image + HEADER_FUNCTION_COUNT),
		.import_count = cl_get_le16(image + HEADER_IMPORT_COUNT),
		.functions_offset = cl_get_le32(image + HEADER_FUNCTIONS_OFFSET),
		.imports_offset = cl_get_le32(image + HEADER_IMPORTS_OFFSET),
		.const_offset = cl_get_le32(image + HEADER_CONST_OFFSET),
		.const_size = cl_get_le32(image + HEADER_CONST_SIZE),
		.code_offset = cl_get_le32(image + HEADER_CODE_OFFSET),
		.code_size = cl_get_le32(image + HEADER_CODE_SIZE),
	};
	return found;
}

/* Whether length bytes from offset are within size bytes. */
static bool fits(uint32_t size, uint32_t offset, uint64_t length)
{
	return offset <= size && length <= size - offset;
}

static bool is_known_format(const uint8_t *image, uint32_t size)
{
	return size >= CL_IMAGE_HEADER && memcmp(image + HEADER_MAGIC, IMAGE_MAGIC, MAGIC_SIZE) == 0 &&
	       cl_get_le16(image + HEADER_FORMAT) == IMAGE_FORMAT;
}

static bool is_own_profile(const uint8_t *image, uint8_t binding)
{
	uint8_t built_for = image[HEADER_BINDING];
	return image[HEADER_PROFILE] == BASE_PROFILE && (built_for == ANY_BINDING || built_for == binding);
}

/* Whether the image is as long as its header says, and every section is inside it. */
static bool has_valid_layout(const uint8_t *image, uint32_t size, const sections *found)
{
	return cl_get_le32(image + HEADER_IMAGE_SIZE) == size && found->function_count != 0 &&
	       fits(size, found->functions_offset, (uint64_t)FUNCTION_ENTRY_SIZE * found->function_count) &&
	       fits(size, found->imports_offset, (uint64_t)IMPORT_SIZE * found->import_count) &&
	       fits(size, found->const_offset, found->const_size) && fits(size, found->code_offset, found->code_size);
}

/* Reads the entries into vm. Each is a function, or absent; the command can't be absent (IMG-5). */
static bool read_entries(cl_vm *vm, const uint8_t *image, uint16_t function_count)
{
	for (int entry = 0; entry < CL_ENTRY_COUNT; entry++) {
		uint16_t index = cl_get_le16(image + HEADER_ENTRIES + ENTRY_SIZE * entry);
		if (index != CL_NO_ENTRY && index >= function_count) {
			return false;
		}
		vm->entry[entry] = index;
	}
	return vm->entry[CL_ENTRY_COMMAND] != CL_NO_ENTRY;
}

/* Whether the platform's areas are large enough for the image (VEX-8, HAL-27). */
static bool has_room(const cl_config *cfg, const uint8_t *image)
{
	if (cl_get_le32(image + HEADER_SESSION_SIZE) > cfg->session_size ||
	    cl_get_le32(image + HEADER_STACK_NEED) > cfg->stack_size) {
		return false;
	}
	return cfg->ops != NULL && cfg->ops_size >= CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE &&
	       (uintptr_t)cfg->ops % CL_HAL_OP_CTX_ALIGN == 0;
}

static bool has_known_natives(const uint8_t *image, const sections *found, bool test_natives)
{
	for (uint16_t i = 0; i < found->import_count; i++) {
		if (!cl_native_known(cl_get_le16(image + found->imports_offset + IMPORT_SIZE * i), test_natives)) {
			return false;
		}
	}
	return true;
}

/* Whether every function's code is in the code section, in the order of the function table (IMG-11). */
static bool has_ordered_functions(const cl_vm *vm)
{
	for (uint16_t i = 0; i < vm->func_count; i++) {
		cl_function function = cl_read_function(vm, i);
		if (function.code_offset > vm->code_size ||
		    (i > 0 && function.code_offset < cl_read_function(vm, (uint16_t)(i - 1u)).code_offset)) {
			return false;
		}
	}
	return true;
}

/* The checks of IMG-11, in their order: the first that fails gives the status. */
static cl_load_status check_image(cl_vm *vm, const cl_config *cfg, const uint8_t *image, uint32_t size, cl_hal *hal)
{
	if (!is_known_format(image, size)) {
		return CL_LOAD_FORMAT;
	}
	if (!is_own_profile(image, cfg->binding)) {
		return CL_LOAD_PROFILE;
	}
	sections found = read_sections(image);
	if (!has_valid_layout(image, size, &found) || !read_entries(vm, image, found.function_count)) {
		return CL_LOAD_LAYOUT;
	}
	if (!has_room(cfg, image)) {
		return CL_LOAD_AREAS;
	}
	if (cl_get_le32(image + HEADER_PERSISTENT_SIZE) > cl_hal_storage_size(hal)) {
		return CL_LOAD_STORAGE;
	}
	if (cl_get_le32(image + HEADER_MAX_ATOMIC) > cl_hal_atomic_capacity(hal)) {
		return CL_LOAD_ATOMIC;
	}
	if (!has_known_natives(image, &found, cfg->test_natives)) {
		return CL_LOAD_NATIVE;
	}
	vm->image = image;
	vm->image_size = size;
	vm->code_off = found.code_offset;
	vm->code_size = found.code_size;
	vm->const_off = found.const_offset;
	vm->const_size = found.const_size;
	vm->func_off = found.functions_offset;
	vm->func_count = found.function_count;
	return has_ordered_functions(vm) ? CL_LOAD_OK : CL_LOAD_LAYOUT;
}

cl_load_status cl_vm_load(cl_vm *vm, const cl_config *config, const uint8_t *image, uint32_t size, cl_hal *hal)
{
	memset(vm, 0, sizeof *vm);
	cl_load_status status = check_image(vm, config, image, size, hal);
	if (status != CL_LOAD_OK) {
		return status;
	}
	vm->session = config->session;
	vm->session_size = cl_get_le32(image + HEADER_SESSION_SIZE);
	vm->stack = config->stack;
	vm->stack_size = config->stack_size;
	vm->budget_cfg = config->budget;
	vm->hal = hal;
	vm->operation_area = (uint8_t *)config->ops;
	memset(vm->operation_area, 0, CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE);
	vm->state = CL_STATE_NOT_INSTALLED;
	return CL_LOAD_OK;
}
