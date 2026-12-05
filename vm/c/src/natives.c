/*
 * natives.c - the native library (HAL-3): the catalog APIs as NATIVE n executes them (vm/bytecode.md section 5).
 *
 * A port of the Python VM's src/cardlang/pyvm/natives.py, check for check, so that both give identical outcomes, and
 * tests/natives_check.py compares the two. It does no cryptography (HAL-1): it takes the arguments off the operand
 * stack (BC-34), resolves identifiers in the single identifier space (PLT-20), keeps the operation table with its
 * lifetimes (BP-14, BP-31), applies the profile's checks in the error precedence of BP-8, and hands views to the HAL
 * as descriptors (HAL-11, HAL-12).
 *
 * This file has the signatures and NATIVE itself, and the test-only catalog. The families of natives are in the files
 * that native_catalog.h names.
 */
#include <string.h>

#include "native_catalog.h"
#ifdef CL_TEST_CATALOG
#include "cl_hal_test.h"
#endif

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

/* A native's signature has a character for each parameter, then one for the result (BC-34). */
#define PARAMETER_VIEW 'v' /* a view, in VIEW_CELLS cells; 's' is a scalar, in one */
#define VIEW_CELLS     2U
#define RESULT_CELL    'c' /* a cell pushed back, u32 or bool; 'n' is none */
#define RESULT_STRUCT  'h' /* a struct, written through an extra cell with the address of its slot */

/* The most cells that a native takes, the struct's address included. */
#define MAX_ARGUMENT_CELLS 12U
/* What NATIVE charges to the budget besides 1 for the instruction and its views' bytes (BC-21). */
#define NATIVE_CHARGE      8U
/* The category of an outcome that is a platform error (BC-37). */
#define CATEGORY_PLATFORM  2U
/* The bits of a result that hold the platform error's code (native_result.h). */
#define ERROR_CODE_MASK    0xFFFFU

/* The natives of the test-only catalog (language/conformance/platform/test-catalog.txt, V-33). */
enum {
	NATIVE_TEST_RESOURCE_CREATE = 0xF000,
	NATIVE_TEST_RESOURCE_DELETE = 0xF001,
	NATIVE_TEST_RESOURCE_READ = 0xF002,
	NATIVE_TEST_RESOURCE_WRITE = 0xF003,
	NATIVE_TEST_SIGN = 0xF004,
	TEST_NATIVES = NATIVE_TEST_SIGN - NATIVE_TEST_RESOURCE_CREATE + 1
};

static const char *const SIGNATURES[CL_BASE_NATIVES + 1] = {
	[CL_NATIVE_KEY_GENERATE] = "ssn",
	[CL_NATIVE_KEY_IMPORT] = "ssvn",
	[CL_NATIVE_KEY_EXPORT_PUBLIC] = "svc",
	[CL_NATIVE_KEY_DELETE] = "sn",
	[CL_NATIVE_DIGEST] = "svvc",
	[CL_NATIVE_MAC] = "ssvvc",
	[CL_NATIVE_SIGN] = "ssvvc",
	[CL_NATIVE_VERIFY] = "ssvvc",
	[CL_NATIVE_AGREE] = "svvc",
	[CL_NATIVE_DERIVE] = "svvvsvc",
	[CL_NATIVE_ENCRYPT] = "ssvvvc",
	[CL_NATIVE_DECRYPT] = "ssvvvc",
	[CL_NATIVE_BEGIN_DIGEST] = "sssn",
	[CL_NATIVE_BEGIN_MAC] = "ssssn",
	[CL_NATIVE_BEGIN_SIGN] = "ssssn",
	[CL_NATIVE_BEGIN_VERIFY] = "ssssn",
	[CL_NATIVE_UPDATE] = "svn",
	[CL_NATIVE_FINISH] = "svc",
	[CL_NATIVE_FINISH_VERIFY] = "svc",
	[CL_NATIVE_CANCEL] = "sn",
	[CL_NATIVE_RANDOM_FILL] = "vc",
	[CL_NATIVE_CBOR_VALIDATE] = "vc",
	[CL_NATIVE_CBOR_HEAD] = "vh",
	[CL_NATIVE_CBOR_SKIP] = "vc",
	[CL_NATIVE_CBOR_WRITE_HEAD] = "ssvc",
	[CL_NATIVE_CBOR_WRITE_INT] = "svc",
	[CL_NATIVE_TLV_HEAD] = "vh",
	[CL_NATIVE_TLV_SKIP] = "vc",
	[CL_NATIVE_TLV_VALIDATE] = "vc",
	[CL_NATIVE_DER_WRITE_HEAD] = "ssvc",
	[CL_NATIVE_DER_WRITE_INTEGER] = "vvc",
	[CL_NATIVE_DER_INTEGER_SIZE] = "vc",
	[CL_NATIVE_CBOR_WRITE_STRING] = "svvc",
	[CL_NATIVE_CBOR_WRITE_BOOL] = "svc",
	[CL_NATIVE_SIGN_DIGEST] = "ssvvc",
	[CL_NATIVE_VERIFY_DIGEST] = "ssvvc",
	[CL_NATIVE_ENCRYPT_AEAD] = "ssvvvvc",
	[CL_NATIVE_DECRYPT_AEAD] = "ssvvvvc",
};
#ifdef CL_TEST_CATALOG
static const char *const TEST_SIGNATURES[TEST_NATIVES] = {"ssn", "sn", "sc", "ssn", "svvc"};
#endif

/* A HAL status as a result: 0, a platform error, or a trap (BC-37). */
int cl_status_result(cl_status status)
{
	if (status == CL_OK) {
		return 0;
	}
	if (status < CL_FIRST_TRAP_STATUS) {
		return cl_error(status);
	}
	return cl_hal_trap(status);
}

static const char *signature(uint16_t number)
{
	if (number >= 1 && number <= CL_BASE_NATIVES) {
		return SIGNATURES[number];
	}
#ifdef CL_TEST_CATALOG
	if (number >= NATIVE_TEST_RESOURCE_CREATE && number <= NATIVE_TEST_SIGN) {
		return TEST_SIGNATURES[number - NATIVE_TEST_RESOURCE_CREATE];
	}
#endif
	return NULL;
}

bool cl_native_known(uint16_t number, bool test_natives)
{
	if (number >= 1 && number <= CL_BASE_NATIVES) {
		return true;
	}
	return test_natives && number >= NATIVE_TEST_RESOURCE_CREATE && signature(number) != NULL;
}

#ifdef CL_TEST_CATALOG
/* The test catalog's kinds of resources, and the byte that its "signature" XORs each byte of the message with. */
enum {
	TEST_RESOURCE_COUNTER = 1,
	TEST_RESOURCE_KEY = 2
};
#define TEST_SIGN_MASK 0x5AU

/* Checks that id is a test resource of kind, and gives its value. */
static int require_test_resource(cl_vm *vm, uint32_t id, uint32_t kind, uint32_t *value)
{
	uint32_t found;
	TRY(cl_status_result(cl_hal_test_resource_get(vm->hal, id, &found, value)));
	return found == kind ? 0 : cl_error(CL_ERR_WRONG_RESOURCE);
}

static int create_test_resource(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	uint32_t kind = cl_take_scalar(arguments);
	return cl_status_result(cl_hal_test_resource_create(vm->hal, id, kind));
}

static int delete_test_resource(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	uint32_t kind;
	uint32_t value;
	TRY(cl_status_result(cl_hal_test_resource_get(vm->hal, id, &kind, &value)));
	return cl_status_result(cl_hal_test_resource_delete(vm->hal, id));
}

static int write_test_counter(cl_vm *vm, cl_arguments *arguments)
{
	uint32_t id = cl_take_scalar(arguments);
	uint32_t value = cl_take_scalar(arguments);
	uint32_t old_value;
	TRY(require_test_resource(vm, id, TEST_RESOURCE_COUNTER, &old_value));
	return cl_status_result(cl_hal_test_resource_set(vm->hal, id, value));
}

static int test_sign(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t key = cl_take_scalar(arguments);
	cl_view message = cl_take_view(arguments);
	cl_view output = cl_take_view(arguments);
	uint32_t value;
	TRY(require_test_resource(vm, key, TEST_RESOURCE_KEY, &value));
	TRY(cl_emit(vm, output, NULL, 0, message, TEST_SIGN_MASK));
	*result = message.length;
	return 0;
}

/* The test-only catalog (V-33). */
static int test_catalog(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result)
{
	cl_arguments arguments = {cells, 0};
	switch (number) {
	case NATIVE_TEST_RESOURCE_CREATE:
		return create_test_resource(vm, &arguments);
	case NATIVE_TEST_RESOURCE_DELETE:
		return delete_test_resource(vm, &arguments);
	case NATIVE_TEST_RESOURCE_READ:
		return require_test_resource(vm, cl_take_scalar(&arguments), TEST_RESOURCE_COUNTER, result);
	case NATIVE_TEST_RESOURCE_WRITE:
		return write_test_counter(vm, &arguments);
	case NATIVE_TEST_SIGN:
		return test_sign(vm, &arguments, result);
	default:
		return CL_TRAP_VM;
	}
}
#endif

static int dispatch(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result)
{
	if (number <= CL_NATIVE_KEY_DELETE) {
		return cl_natives_keys(vm, number, cells, result);
	}
	if (number <= CL_NATIVE_DECRYPT || (number >= CL_NATIVE_SIGN_DIGEST && number <= CL_NATIVE_DECRYPT_AEAD)) {
		return cl_natives_one_shot(vm, number, cells, result);
	}
	if (number <= CL_NATIVE_RANDOM_FILL) {
		return cl_natives_multi_part(vm, number, cells, result);
	}
	if (number <= CL_NATIVE_CBOR_WRITE_BOOL) {
		return cl_natives_codecs(vm, number, cells, result);
	}
#ifdef CL_TEST_CATALOG
	if (number >= NATIVE_TEST_RESOURCE_CREATE) {
		return test_catalog(vm, number, cells, result);
	}
#endif
	return CL_TRAP_VM;
}

/* How many cells the parameters of a signature take. */
static uint32_t count_cells(const char *parameters, uint32_t parameter_count)
{
	uint32_t cells = 0;
	for (uint32_t i = 0; i < parameter_count; i++) {
		cells += parameters[i] == PARAMETER_VIEW ? VIEW_CELLS : 1U;
	}
	return cells;
}

/* How many bytes the views among the arguments have. */
static uint32_t count_view_bytes(const char *parameters, uint32_t parameter_count, const uint32_t *cells)
{
	uint32_t view_bytes = 0;
	uint32_t cell = 0;
	for (uint32_t i = 0; i < parameter_count; i++) {
		if (parameters[i] == PARAMETER_VIEW) {
			/* The length follows the address. */
			view_bytes += cells[cell + 1];
			cell += VIEW_CELLS;
		} else {
			cell++;
		}
	}
	return view_bytes;
}

/*
 * NATIVE n (BC-21, BC-34): pops the arguments, charges the budget, runs the native, and reports the outcome through
 * out_cat and out_code, then pushes a cell result (0 after an error).
 */
int cl_native_call(cl_vm *vm, uint16_t number)
{
	const char *parameters = signature(number);
	if (parameters == NULL) {
		return CL_TRAP_VM;
	}
	uint32_t parameter_count = (uint32_t)strlen(parameters) - 1;
	char result_kind = parameters[parameter_count];
	uint32_t cell_count = count_cells(parameters, parameter_count);
	if (result_kind == RESULT_STRUCT) {
		cell_count++;
	}

	uint32_t cells[MAX_ARGUMENT_CELLS];
	for (uint32_t i = cell_count; i-- > 0;) {
		TRY(cl_pop(vm, &cells[i]));
	}
	TRY(cl_charge(vm, NATIVE_CHARGE + cl_blocks(count_view_bytes(parameters, parameter_count, cells))));

	uint32_t result = 0;
	int outcome = dispatch(vm, number, cells, &result);
	if (cl_is_error(outcome)) {
		vm->out_cat = CATEGORY_PLATFORM;
		vm->out_code = (uint16_t)(outcome & ERROR_CODE_MASK);
		result = 0;
	} else if (outcome != 0) {
		return outcome;
	} else {
		vm->out_cat = 0;
		vm->out_code = 0;
	}
	if (result_kind == RESULT_CELL) {
		TRY(cl_push(vm, result));
	}
	return 0;
}
