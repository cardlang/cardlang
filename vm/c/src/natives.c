/*
 * natives.c - the native library (HAL-3): the catalog APIs as NATIVE n executes them (vm/bytecode.md section 5).
 *
 * A port of the Python VM's src/cardlang/pyvm/natives.py, check for check, so that both give identical outcomes. It
 * does no cryptography (HAL-1): it takes the arguments off the operand stack (BC-34), resolves identifiers in the
 * single identifier space (PLT-20), keeps the operation table with its lifetimes (BP-14, BP-31), applies the profile's
 * checks in the error precedence of BP-8, and hands views to the HAL as descriptors (HAL-11, HAL-12). BER-TLV and DER
 * are implemented here (V-5), without recursion: the nesting is an explicit stack of at most 16 levels. CBOR is in
 * cbor.c.
 *
 * Convention: a function returns 0 for success, a trap code (vm_internal.h), or cl_error(code) for a platform error.
 */
#include <string.h>
#include "byte_source.h"
#include "cbor.h"
#include "native_result.h"
#include "utf8.h"
#include "vm_internal.h"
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

/* Keeps a function's locals in a frame of their own, off the stack of its caller. */
#if defined(_MSC_VER)
#define NOINLINE __declspec(noinline)
#else
#define NOINLINE __attribute__((noinline))
#endif

/* The natives of the Base Profile, by number (vm/bytecode.md section 5, isa.py). */
enum {
	NATIVE_KEY_GENERATE = 1,
	NATIVE_KEY_IMPORT = 2,
	NATIVE_KEY_EXPORT_PUBLIC = 3,
	NATIVE_KEY_DELETE = 4,
	NATIVE_DIGEST = 5,
	NATIVE_MAC = 6,
	NATIVE_SIGN = 7,
	NATIVE_VERIFY = 8,
	NATIVE_AGREE = 9,
	NATIVE_DERIVE = 10,
	NATIVE_ENCRYPT = 11,
	NATIVE_DECRYPT = 12,
	NATIVE_BEGIN_DIGEST = 13,
	NATIVE_BEGIN_MAC = 14,
	NATIVE_BEGIN_SIGN = 15,
	NATIVE_BEGIN_VERIFY = 16,
	NATIVE_UPDATE = 17,
	NATIVE_FINISH = 18,
	NATIVE_FINISH_VERIFY = 19,
	NATIVE_CANCEL = 20,
	NATIVE_RANDOM_FILL = 21,
	NATIVE_CBOR_VALIDATE = 22,
	NATIVE_CBOR_HEAD = 23,
	NATIVE_CBOR_SKIP = 24,
	NATIVE_CBOR_WRITE_HEAD = 25,
	NATIVE_CBOR_WRITE_INT = 26,
	NATIVE_TLV_HEAD = 27,
	NATIVE_TLV_SKIP = 28,
	NATIVE_TLV_VALIDATE = 29,
	NATIVE_DER_WRITE_HEAD = 30,
	NATIVE_DER_WRITE_INTEGER = 31,
	NATIVE_DER_INTEGER_SIZE = 32,
	NATIVE_CBOR_WRITE_STRING = 33,
	NATIVE_CBOR_WRITE_BOOL = 34,
	NATIVE_SIGN_DIGEST = 35,
	NATIVE_VERIFY_DIGEST = 36,
	NATIVE_ENCRYPT_AEAD = 37,
	NATIVE_DECRYPT_AEAD = 38,
	BASE_NATIVES = NATIVE_DECRYPT_AEAD
};

/* The natives of the test-only catalog (language/conformance/platform/test-catalog.txt, V-33). */
enum {
	NATIVE_TEST_RESOURCE_CREATE = 0xF000,
	NATIVE_TEST_RESOURCE_DELETE = 0xF001,
	NATIVE_TEST_RESOURCE_READ = 0xF002,
	NATIVE_TEST_RESOURCE_WRITE = 0xF003,
	NATIVE_TEST_SIGN = 0xF004,
	TEST_NATIVES = NATIVE_TEST_SIGN - NATIVE_TEST_RESOURCE_CREATE + 1
};

/* The kinds of the test catalog's resources, and the byte that its "signature" XORs each message byte with. */
enum {
	TEST_RESOURCE_COUNTER = 1,
	TEST_RESOURCE_KEY = 2
};
#define TEST_SIGN_MASK 0x5AU

/* A native's signature: a character per parameter, then one for the result (BC-34). */
#define PARAMETER_VIEW 'v' /* a view, in two cells: the address and the length */
#define RESULT_CELL    'c' /* a cell pushed back, u32 or bool */
#define RESULT_STRUCT  'h' /* a struct written through an extra cell with the address of its slot */

/* The most cells that a native takes, the struct's address included. */
#define MAX_ARGUMENT_CELLS 12U
/* What NATIVE charges to the budget besides 1 for the instruction and its views' bytes (BC-21). */
#define NATIVE_CHARGE      8U
/* The category of an outcome that is a platform error (BC-37). */
#define CATEGORY_PLATFORM  2U
/* HAL statuses below this are platform errors, and those from it on are traps (HAL-7). */
#define FIRST_TRAP_STATUS  0x0100U
/* The OperationLifetime that ends with the command (BP-14). */
enum {
	LIFETIME_COMMAND = 0
};

/* Sets of key types, as masks of bits by cl_key_type. */
#define KEY_TYPES_ANY        0x1FU
#define KEY_TYPES_AES        ((1U << CL_KEY_AES128) | (1U << CL_KEY_AES256))
#define KEY_TYPES_EC_PRIVATE (1U << CL_KEY_EC_P256_PRIVATE)
#define KEY_TYPES_EC         ((1U << CL_KEY_EC_P256_PRIVATE) | (1U << CL_KEY_EC_P256_PUBLIC))
#define KEY_TYPES_HMAC       (1U << CL_KEY_HMAC256)

/* The sizes of the algorithms' keys, results and parameters, in bytes (BP-18, BP-29). */
#define AES128_KEY_SIZE      16U
#define AES256_KEY_SIZE      32U
#define P256_PRIVATE_SIZE    32U
#define P256_PUBLIC_SIZE     65U /* uncompressed: 0x04, then x and y */
#define HMAC256_KEY_SIZE     32U
#define SHA256_SIZE          32U
#define ECDSA_SIGNATURE_SIZE 64U /* r and s */
#define ECDH_SECRET_SIZE     32U
#define HKDF_MAX_LENGTH      8160U /* 255 blocks of SHA-256 (RFC 5869) */
#define AES_BLOCK_SIZE       16U
#define GCM_NONCE_SIZE       12U
#define GCM_TAG_SIZE         16U

/* BER-TLV (BP-41): the first byte of a tag, and of a length. */
#define TLV_MAX_DEPTH        16U /* the nesting that validate must support (BP-36, BP-45) */
#define TLV_CLASS_SHIFT      6U
#define TLV_CONSTRUCTED      0x20U
#define TLV_TAG_NUMBER_MASK  0x1FU /* all ones: more bytes of the tag follow */
#define TLV_MORE_TAG_BYTES   0x80U /* set in each subsequent byte of the tag but the last */
#define TLV_MAX_TAG_BYTES    4U
#define TLV_LONG_LENGTH      0x80U /* set: the number of length bytes that follow; alone: indefinite */
#define TLV_RESERVED_LENGTH  0xFFU
#define TLV_MAX_LENGTH_BYTES 4U
#define DER_INTEGER_TAG      0x02U
#define DER_INTEGER_SIGN     0x80U
#define CBOR_FALSE           0xF4U
#define CBOR_TRUE            0xF5U
#define INT32_SIGN           0x80000000U

/* How many bytes emit copies through the stack at a time. */
#define EMIT_CHUNK_SIZE 64U

/* A HAL status as a result: 0, a platform error, or a trap (BC-37). */
int cl_status_result(cl_status status)
{
	if (status == CL_OK) {
		return 0;
	}
	if (status < FIRST_TRAP_STATUS) {
		return cl_error(status);
	}
	return cl_hal_trap(status);
}

/*
 * The signatures, by native number. A parameter is 's' a scalar cell or 'v' a view, and the result is 'n' none,
 * RESULT_CELL or RESULT_STRUCT.
 */
static const char *const SIGNATURES[BASE_NATIVES + 1] = {
	[NATIVE_KEY_GENERATE] = "ssn",
	[NATIVE_KEY_IMPORT] = "ssvn",
	[NATIVE_KEY_EXPORT_PUBLIC] = "svc",
	[NATIVE_KEY_DELETE] = "sn",
	[NATIVE_DIGEST] = "svvc",
	[NATIVE_MAC] = "ssvvc",
	[NATIVE_SIGN] = "ssvvc",
	[NATIVE_VERIFY] = "ssvvc",
	[NATIVE_AGREE] = "svvc",
	[NATIVE_DERIVE] = "svvvsvc",
	[NATIVE_ENCRYPT] = "ssvvvc",
	[NATIVE_DECRYPT] = "ssvvvc",
	[NATIVE_BEGIN_DIGEST] = "sssn",
	[NATIVE_BEGIN_MAC] = "ssssn",
	[NATIVE_BEGIN_SIGN] = "ssssn",
	[NATIVE_BEGIN_VERIFY] = "ssssn",
	[NATIVE_UPDATE] = "svn",
	[NATIVE_FINISH] = "svc",
	[NATIVE_FINISH_VERIFY] = "svc",
	[NATIVE_CANCEL] = "sn",
	[NATIVE_RANDOM_FILL] = "vc",
	[NATIVE_CBOR_VALIDATE] = "vc",
	[NATIVE_CBOR_HEAD] = "vh",
	[NATIVE_CBOR_SKIP] = "vc",
	[NATIVE_CBOR_WRITE_HEAD] = "ssvc",
	[NATIVE_CBOR_WRITE_INT] = "svc",
	[NATIVE_TLV_HEAD] = "vh",
	[NATIVE_TLV_SKIP] = "vc",
	[NATIVE_TLV_VALIDATE] = "vc",
	[NATIVE_DER_WRITE_HEAD] = "ssvc",
	[NATIVE_DER_WRITE_INTEGER] = "vvc",
	[NATIVE_DER_INTEGER_SIZE] = "vc",
	[NATIVE_CBOR_WRITE_STRING] = "svvc",
	[NATIVE_CBOR_WRITE_BOOL] = "svc",
	[NATIVE_SIGN_DIGEST] = "ssvvc",
	[NATIVE_VERIFY_DIGEST] = "ssvvc",
	[NATIVE_ENCRYPT_AEAD] = "ssvvvvc",
	[NATIVE_DECRYPT_AEAD] = "ssvvvvc",
};
#ifdef CL_TEST_CATALOG
static const char *const TEST_SIGNATURES[TEST_NATIVES] = {"ssn", "sn", "sc", "ssn", "svvc"};
#endif

static const char *signature(uint16_t number)
{
	if (number >= 1 && number <= BASE_NATIVES) {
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
	if (number >= 1 && number <= BASE_NATIVES) {
		return true;
	}
	return test_natives && number >= NATIVE_TEST_RESOURCE_CREATE && signature(number) != NULL;
}

/* The state of an input view's reader in persistent storage (HAL-11). */
typedef struct {
	cl_vm *vm;
	uint32_t offset;
} reader_state;

static cl_status read_persistent(const cl_in *input, uint32_t offset, uint8_t *destination, uint32_t length)
{
	const reader_state *reader = (const reader_state *)input->ctx;
	return cl_hal_read(reader->vm->hal, reader->offset + offset, destination, length);
}

/* An input: a pointer for RAM and CONST, a reader for PERSISTENT. */
static int open_input(cl_vm *vm, uint32_t address, uint32_t length, cl_in *input, reader_state *reader)
{
	memset(input, 0, sizeof *input);
	input->len = length;
	if (CL_TAG(address) == CL_R_PERSISTENT) {
		reader->vm = vm;
		reader->offset = CL_OFF(address);
		input->read = read_persistent;
		input->ctx = reader;
		return 0;
	}
	input->ptr = cl_region(vm, address, length, false);
	return input->ptr != NULL ? 0 : CL_TRAP_VM;
}

/*
 * The state of an output view's writer in persistent storage (HAL-12). The writer opens its atomic update at the
 * HAL's first write, which comes only once the call can no longer fail (HAL-8): so an error is never turned into a
 * trap by the update. The update covers the expected length of the result.
 */
typedef struct {
	cl_vm *vm;
	uint32_t offset;
	uint32_t length;
	bool is_open;
} writer_state;

static cl_status write_persistent(const cl_out *output, uint32_t offset, const uint8_t *source, uint32_t length)
{
	writer_state *writer = (writer_state *)output->ctx;
	if (!writer->is_open) {
		cl_status status = cl_hal_update_begin(writer->vm->hal, writer->offset, writer->length);
		if (status != CL_OK) {
			return status;
		}
		writer->is_open = true;
		writer->vm->atomic = 1;
	}
	return cl_hal_update_write(writer->vm->hal, writer->offset + offset, source, length);
}

static int open_output(cl_vm *vm, uint32_t address, uint32_t capacity, uint32_t expected_length, cl_out *output,
		       writer_state *writer)
{
	memset(output, 0, sizeof *output);
	memset(writer, 0, sizeof *writer);
	output->cap = capacity;
	if (CL_TAG(address) == CL_R_PERSISTENT) {
		writer->vm = vm;
		writer->offset = CL_OFF(address);
		writer->length = expected_length < capacity ? expected_length : capacity;
		output->write = write_persistent;
		output->ctx = writer;
		return 0;
	}
	output->ptr = cl_region(vm, address, capacity, true);
	return output->ptr != NULL ? 0 : CL_TRAP_VM;
}

/*
 * After the HAL call: closes the writer's update on success, and aborts it on an error (VEX-28). A trap leaves it to
 * the VM's cleanup.
 */
static int close_output(cl_vm *vm, writer_state *writer, cl_status status)
{
	if (writer->vm != NULL && writer->is_open) {
		if (status == CL_OK) {
			status = cl_hal_update_end(vm->hal);
			vm->atomic = 0;
		} else if (status < FIRST_TRAP_STATUS) {
			/* The error is the outcome, whatever the abort says. */
			(void)cl_hal_update_abort(vm->hal);
			vm->atomic = 0;
		}
	}
	return cl_status_result(status);
}

/*
 * Writes a head, in C memory, then the bytes of a view, each XORed with mask, into an output view: one atomic update
 * into PERSISTENT. As if the view were read whole first (HAL-13).
 */
static int emit(cl_vm *vm, uint32_t output, uint32_t capacity, const uint8_t *head, uint32_t head_length,
		uint32_t content, uint32_t content_length, uint8_t mask)
{
	if ((uint64_t)head_length + content_length > capacity) {
		/* Nothing is written (BP-6, BP-7). */
		return cl_error(CL_ERR_CAPACITY);
	}
	uint32_t total = head_length + content_length;
	if (CL_TAG(output) == CL_R_PERSISTENT) {
		cl_hal *hal = vm->hal;
		TRY(cl_status_result(cl_hal_update_begin(hal, CL_OFF(output), total)));
		vm->atomic = 1;
		if (head_length != 0) {
			TRY(cl_status_result(cl_hal_update_write(hal, CL_OFF(output), head, head_length)));
		}
		uint8_t chunk[EMIT_CHUNK_SIZE];
		for (uint32_t done = 0; done < content_length;) {
			uint32_t chunk_length =
				content_length - done < sizeof chunk ? content_length - done : (uint32_t)sizeof chunk;
			/* Reads don't see the open update (HAL-20). */
			TRY(cl_read(vm, content + done, chunk, chunk_length));
			for (uint32_t i = 0; i < chunk_length; i++) {
				chunk[i] ^= mask;
			}
			TRY(cl_status_result(
				cl_hal_update_write(hal, CL_OFF(output) + head_length + done, chunk, chunk_length)));
			done += chunk_length;
		}
		memset(chunk, 0, sizeof chunk);
		TRY(cl_status_result(cl_hal_update_end(hal)));
		vm->atomic = 0;
		return 0;
	}
	uint8_t *destination = cl_region(vm, output, total, true);
	if (destination == NULL) {
		return CL_TRAP_VM;
	}
	if (content_length != 0) {
		/* A memmove from RAM, and chunks from PERSISTENT. */
		TRY(cl_read(vm, content, destination + head_length, content_length));
	}
	if (mask != 0) {
		for (uint32_t i = 0; i < content_length; i++) {
			destination[head_length + i] ^= mask;
		}
	}
	if (head_length != 0) {
		/* After the content, which may overlap the head's bytes. */
		memcpy(destination, head, head_length);
	}
	return 0;
}

/* The head of a BER-TLV object (BP-41 to BP-46, testtlv.py). */
typedef struct {
	uint32_t tag;
	uint32_t length;
	uint32_t size;
	uint8_t tag_class;
	bool constructed;
} tlv_head;

/* Reads the head of the object at [start, end). */
static int read_tlv_head(cl_byte_source *source, uint32_t start, uint32_t end, tlv_head *head)
{
	uint32_t available = end - start;
	uint32_t size = 1;
	if (available == 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	uint8_t first = cl_source_byte(source, start);
	if ((first & TLV_TAG_NUMBER_MASK) == TLV_TAG_NUMBER_MASK) {
		for (;;) {
			if (size >= available) {
				return cl_error(CL_ERR_MALFORMED);
			}
			size++;
			if ((cl_source_byte(source, start + size - 1) & TLV_MORE_TAG_BYTES) == 0) {
				break;
			}
		}
	}
	if (size > TLV_MAX_TAG_BYTES) {
		return cl_error(CL_ERR_UNSUPPORTED);
	}
	uint32_t tag = 0;
	for (uint32_t i = 0; i < size; i++) {
		tag = (tag << 8) | cl_source_byte(source, start + i);
	}
	if (size >= available) {
		return cl_error(CL_ERR_MALFORMED);
	}
	size++;
	uint8_t length_byte = cl_source_byte(source, start + size - 1);
	uint32_t length;
	if (length_byte < TLV_LONG_LENGTH) {
		length = length_byte;
	} else if (length_byte == TLV_LONG_LENGTH || length_byte == TLV_RESERVED_LENGTH) {
		/* Indefinite, or reserved. */
		return cl_error(CL_ERR_MALFORMED);
	} else if (length_byte > TLV_LONG_LENGTH + TLV_MAX_LENGTH_BYTES) {
		return cl_error(CL_ERR_UNSUPPORTED);
	} else {
		uint32_t length_bytes = length_byte - TLV_LONG_LENGTH;
		if (length_bytes > available - size) {
			return cl_error(CL_ERR_MALFORMED);
		}
		length = 0;
		for (uint32_t i = 0; i < length_bytes; i++) {
			length = (length << 8) | cl_source_byte(source, start + size + i);
		}
		size += length_bytes;
	}
	if (length > available - size) {
		return cl_error(CL_ERR_MALFORMED);
	}
	head->tag = tag;
	head->tag_class = (uint8_t)(first >> TLV_CLASS_SHIFT);
	head->constructed = (first & TLV_CONSTRUCTED) != 0;
	head->length = length;
	head->size = size;
	return 0;
}

/* testtlv._validate, with the ends of the enclosing objects on a stack. */
static NOINLINE int validate_tlv(cl_byte_source *source, uint32_t *end)
{
	uint32_t ends[TLV_MAX_DEPTH];
	uint32_t depth = 0;
	uint32_t position = 0;
	uint32_t first_end = 0;
	for (;;) {
		if (depth + 1 > TLV_MAX_DEPTH) {
			return cl_error(CL_ERR_UNSUPPORTED);
		}
		tlv_head head;
		TRY(read_tlv_head(source, position, depth != 0 ? ends[depth - 1] : source->length, &head));
		if (depth == 0) {
			first_end = head.size + head.length;
		}
		if (head.constructed && head.length > 0) {
			ends[depth] = position + head.size + head.length;
			depth++;
			position += head.size;
			continue;
		}
		position += head.size + head.length;
		while (depth != 0 && position == ends[depth - 1]) {
			depth--;
		}
		if (depth == 0) {
			*end = first_end;
			return 0;
		}
	}
}

/* Writes a DER length, and returns its size. */
static uint32_t write_der_length(uint32_t length, uint8_t *output)
{
	if (length < TLV_LONG_LENGTH) {
		output[0] = (uint8_t)length;
		return 1;
	}
	uint32_t length_bytes = length > 0xFFFFFF ? 4 : length > 0xFFFF ? 3 : length > 0xFF ? 2 : 1;
	output[0] = (uint8_t)(TLV_LONG_LENGTH | length_bytes);
	for (uint32_t i = 0; i < length_bytes; i++) {
		output[1 + i] = (uint8_t)(length >> (8 * (length_bytes - 1 - i)));
	}
	return 1 + length_bytes;
}

/* Writes the DER head of tag and length, after checking that the tag is a well-formed BER-TLV tag (BP-46). */
static int write_der_head(uint32_t tag, uint32_t length, uint8_t *output, uint32_t *size)
{
	if (tag == 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	uint8_t tag_bytes[TLV_MAX_TAG_BYTES] = {(uint8_t)(tag >> 24), (uint8_t)(tag >> 16), (uint8_t)(tag >> 8),
						(uint8_t)tag};
	uint32_t leading_zeros = 0;
	while (tag_bytes[leading_zeros] == 0) {
		leading_zeros++;
	}
	uint32_t tag_size = TLV_MAX_TAG_BYTES - leading_zeros;
	const uint8_t *tag_start = tag_bytes + leading_zeros;
	if (((tag_start[0] & TLV_TAG_NUMBER_MASK) == TLV_TAG_NUMBER_MASK) != (tag_size > 1)) {
		return cl_error(CL_ERR_MALFORMED);
	}
	for (uint32_t i = 1; i + 1 < tag_size; i++) {
		if ((tag_start[i] & TLV_MORE_TAG_BYTES) == 0) {
			return cl_error(CL_ERR_MALFORMED);
		}
	}
	if (tag_size > 1 && (tag_start[tag_size - 1] & TLV_MORE_TAG_BYTES) != 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	memcpy(output, tag_start, tag_size);
	*size = tag_size + write_der_length(length, output + tag_size);
	return 0;
}

/*
 * The DER INTEGER of an unsigned big-endian magnitude: writes its head, with a 0x00 byte if one is needed, and finds
 * where the content starts in the magnitude, after its leading zeros.
 */
static int write_der_integer_head(cl_byte_source *magnitude, uint8_t *head, uint32_t *head_length,
				  uint32_t *content_start)
{
	uint32_t start = 0;
	while (start < magnitude->length && cl_source_byte(magnitude, start) == 0) {
		start++;
	}
	uint32_t content_length = magnitude->length - start;
	bool needs_pad = content_length == 0 || (cl_source_byte(magnitude, start) & DER_INTEGER_SIGN) != 0;
	head[0] = DER_INTEGER_TAG;
	uint32_t size = 1 + write_der_length(content_length + (needs_pad ? 1U : 0U), head + 1);
	if (needs_pad) {
		head[size] = 0x00;
		size++;
	}
	*head_length = size;
	*content_start = start;
	return 0;
}

/* The slot of the operation with this identifier, or -1 (PLT-20, PLT-22). */
static int find_operation(const cl_vm *vm, uint32_t id)
{
	for (int slot = 0; slot < (int)CL_OP_SLOTS; slot++) {
		if (vm->op[slot].used && vm->op[slot].id == id) {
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

static bool is_id_in_use(cl_vm *vm, uint32_t id)
{
	return key_exists(vm, id) || find_operation(vm, id) >= 0 || resource_exists(vm, id);
}

/* Checks that id is a key of one of the types in allowed, and gives its type if type isn't NULL. */
static int require_key(cl_vm *vm, uint32_t id, uint32_t allowed, cl_key_type *type)
{
	cl_key_type found;
	cl_key_storage storage;
	if (cl_hal_key_info(vm->hal, id, &found, &storage) != CL_OK) {
		return cl_error(find_operation(vm, id) >= 0 || resource_exists(vm, id) ? CL_ERR_WRONG_RESOURCE
										       : CL_ERR_NOT_FOUND);
	}
	if ((allowed & (1U << found)) == 0) {
		return cl_error(CL_ERR_WRONG_RESOURCE);
	}
	if (type != NULL) {
		*type = found;
	}
	return 0;
}

/* Finds the slot of the operation id. */
static int require_operation(cl_vm *vm, uint32_t id, int *slot)
{
	*slot = find_operation(vm, id);
	if (*slot >= 0) {
		return 0;
	}
	return cl_error(resource_exists(vm, id) || key_exists(vm, id) ? CL_ERR_WRONG_RESOURCE : CL_ERR_NOT_FOUND);
}

/* The HAL's context of the operation in slot (HAL-27). */
static void *operation_context(cl_vm *vm, int slot)
{
	return vm->ops + (uint32_t)slot * CL_HAL_OP_CTX_SIZE;
}

static void drop_operation(cl_vm *vm, int slot)
{
	/* The operation is gone either way. */
	(void)cl_hal_op_abort(vm->hal, operation_context(vm, slot));
	memset(&vm->op[slot], 0, sizeof vm->op[slot]);
}

/* Drops the operations whose lifetime is the command (VEX-48). */
void cl_natives_end_command(cl_vm *vm)
{
	for (int slot = 0; slot < (int)CL_OP_SLOTS; slot++) {
		if (vm->op[slot].used && vm->op[slot].lifetime == LIFETIME_COMMAND) {
			drop_operation(vm, slot);
		}
	}
}

void cl_natives_drop_session(cl_vm *vm)
{
	for (int slot = 0; slot < (int)CL_OP_SLOTS; slot++) {
		if (vm->op[slot].used) {
			drop_operation(vm, slot);
		}
	}
}

/* card.key.generate and card.key.import (BP-18 to BP-25). The KeySpec is two bytes: the type and the storage. */
static int create_key(cl_vm *vm, uint32_t id, uint32_t spec_address, bool generate, uint32_t material,
		      uint32_t material_length)
{
	static const uint8_t key_sizes[] = {
		[CL_KEY_AES128] = AES128_KEY_SIZE,
		[CL_KEY_AES256] = AES256_KEY_SIZE,
		[CL_KEY_EC_P256_PRIVATE] = P256_PRIVATE_SIZE,
		[CL_KEY_EC_P256_PUBLIC] = P256_PUBLIC_SIZE,
		[CL_KEY_HMAC256] = HMAC256_KEY_SIZE,
	};
	uint8_t spec[2];
	TRY(cl_read(vm, spec_address, spec, 2));
	if (spec[0] > CL_KEY_HMAC256 || spec[1] > CL_STORAGE_COMMAND) {
		return CL_TRAP_VM;
	}
	if (is_id_in_use(vm, id)) {
		return cl_error(CL_ERR_ALREADY_EXISTS);
	}
	if (generate && spec[0] == CL_KEY_EC_P256_PUBLIC) {
		return cl_error(CL_ERR_UNSUPPORTED);
	}
	if (id == 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	if (generate) {
		return cl_status_result(
			cl_hal_key_generate(vm->hal, id, (cl_key_type)spec[0], (cl_key_storage)spec[1]));
	}
	if (material_length != key_sizes[spec[0]]) {
		return cl_error(CL_ERR_MALFORMED);
	}
	cl_in input;
	reader_state reader;
	TRY(open_input(vm, material, material_length, &input, &reader));
	return cl_status_result(cl_hal_key_import(vm->hal, id, (cl_key_type)spec[0], (cl_key_storage)spec[1], &input));
}

/* card.crypto.begin_* (BP-31): the checks in the order of BP-8, then a free slot. */
static int begin(cl_vm *vm, uint32_t id, cl_op_purpose purpose, uint32_t key, uint32_t algorithm, uint32_t lifetime)
{
	static const uint32_t key_types[] = {
		[CL_OP_DIGEST] = 0,
		[CL_OP_MAC] = KEY_TYPES_HMAC,
		[CL_OP_SIGN] = KEY_TYPES_EC_PRIVATE,
		[CL_OP_VERIFY] = KEY_TYPES_EC,
	};
	int key_error = 0;
	if (purpose != CL_OP_DIGEST) {
		key_error = require_key(vm, key, key_types[purpose], NULL);
		if (key_error == cl_error(CL_ERR_NOT_FOUND)) {
			return key_error;
		}
	}
	if (is_id_in_use(vm, id)) {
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
		if (!vm->op[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		return cl_error(CL_ERR_CAPACITY);
	}
	TRY(cl_status_result(cl_hal_op_begin(vm->hal, operation_context(vm, slot), purpose, key, algorithm)));
	vm->op[slot].used = 1;
	vm->op[slot].id = id;
	vm->op[slot].purpose = (uint8_t)purpose;
	vm->op[slot].lifetime = (uint8_t)lifetime;
	return 0;
}

/* A one-shot HAL call writing into an output view; the call is made between open_output and close_output. */
#define HAL_OUT(oa, ocap, expect, call)                                                                                \
	do {                                                                                                           \
		cl_out out;                                                                                            \
		writer_state w;                                                                                        \
		uint32_t n_ = 0;                                                                                       \
		TRY(open_output(vm, (oa), (ocap), (expect), &out, &w));                                                \
		TRY(close_output(vm, &w, (call)));                                                                     \
		*result = n_;                                                                                          \
	} while (0)

/*
 * Each family of natives has its own function and frame, so only one family's locals are on the C stack at a time.
 * Each takes the native's argument cells, and returns its cell result through result, or writes its struct at
 * struct_address.
 */

/* card.key (BP-18 to BP-25). */
static NOINLINE int keys(cl_vm *vm, uint16_t number, const uint32_t *args, uint32_t *result, uint32_t struct_address)
{
	cl_hal *hal = vm->hal;
	cl_key_type type;
	(void)hal;
	(void)number;
	(void)result;
	(void)struct_address;
	switch (number) {
	case NATIVE_KEY_GENERATE:
		return create_key(vm, args[0], args[1], true, 0, 0);
	case NATIVE_KEY_IMPORT:
		return create_key(vm, args[0], args[1], false, args[2], args[3]);
	case NATIVE_KEY_EXPORT_PUBLIC:
		TRY(require_key(vm, args[0], KEY_TYPES_ANY, &type));
		if ((KEY_TYPES_EC & (1U << type)) == 0) {
			return cl_error(CL_ERR_WRONG_RESOURCE);
		}
		if (args[2] < P256_PUBLIC_SIZE) {
			return cl_error(CL_ERR_CAPACITY);
		}
		HAL_OUT(args[1], args[2], P256_PUBLIC_SIZE, cl_hal_key_export_public(hal, args[0], &out, &n_));
		return 0;
	case NATIVE_KEY_DELETE:
		TRY(require_key(vm, args[0], KEY_TYPES_ANY, NULL));
		return cl_status_result(cl_hal_key_delete(hal, args[0]));
	default:
		return CL_TRAP_VM;
	}
}

/* One-shot cryptography (BP-29). */
static NOINLINE int one_shot(cl_vm *vm, uint16_t number, const uint32_t *args, uint32_t *result,
			     uint32_t struct_address)
{
	cl_hal *hal = vm->hal;
	cl_in first;
	cl_in second;
	cl_in third;
	reader_state first_reader;
	reader_state second_reader;
	reader_state third_reader;
	bool valid = false;
	(void)hal;
	(void)number;
	(void)result;
	(void)struct_address;
	switch (number) {
	case NATIVE_DIGEST:
		TRY(open_input(vm, args[1], args[2], &first, &first_reader));
		HAL_OUT(args[3], args[4], SHA256_SIZE, cl_hal_digest(hal, (cl_digest_alg)args[0], &first, &out, &n_));
		return 0;
	case NATIVE_MAC:
		TRY(require_key(vm, args[0], KEY_TYPES_HMAC, NULL));
		TRY(open_input(vm, args[2], args[3], &first, &first_reader));
		HAL_OUT(args[4], args[5], SHA256_SIZE,
			cl_hal_mac(hal, args[0], (cl_mac_alg)args[1], &first, &out, &n_));
		return 0;
	case NATIVE_SIGN:
		TRY(require_key(vm, args[0], KEY_TYPES_EC_PRIVATE, NULL));
		TRY(open_input(vm, args[2], args[3], &first, &first_reader));
		HAL_OUT(args[4], args[5], ECDSA_SIGNATURE_SIZE,
			cl_hal_sign(hal, args[0], (cl_sig_alg)args[1], &first, &out, &n_));
		return 0;
	case NATIVE_VERIFY:
	case NATIVE_VERIFY_DIGEST:
		TRY(require_key(vm, args[0], KEY_TYPES_EC, NULL));
		if (number == NATIVE_VERIFY_DIGEST && args[3] != SHA256_SIZE) {
			return cl_error(CL_ERR_MALFORMED);
		}
		TRY(open_input(vm, args[2], args[3], &first, &first_reader));
		TRY(open_input(vm, args[4], args[5], &second, &second_reader));
		TRY(cl_status_result(
			number == NATIVE_VERIFY
				? cl_hal_verify(hal, args[0], (cl_sig_alg)args[1], &first, &second, &valid)
				: cl_hal_verify_digest(hal, args[0], (cl_sig_alg)args[1], &first, &second, &valid)));
		*result = valid;
		return 0;
	case NATIVE_SIGN_DIGEST:
		TRY(require_key(vm, args[0], KEY_TYPES_EC_PRIVATE, NULL));
		if (args[3] != SHA256_SIZE) {
			return cl_error(CL_ERR_MALFORMED);
		}
		TRY(open_input(vm, args[2], args[3], &first, &first_reader));
		HAL_OUT(args[4], args[5], ECDSA_SIGNATURE_SIZE,
			cl_hal_sign_digest(hal, args[0], (cl_sig_alg)args[1], &first, &out, &n_));
		return 0;
	case NATIVE_AGREE:
		TRY(require_key(vm, args[0], KEY_TYPES_EC_PRIVATE, NULL));
		TRY(open_input(vm, args[1], args[2], &first, &first_reader));
		HAL_OUT(args[3], args[4], ECDH_SECRET_SIZE, cl_hal_agree(hal, args[0], &first, &out, &n_));
		return 0;
	case NATIVE_DERIVE:
		if (args[7] < 1 || args[7] > HKDF_MAX_LENGTH) {
			return cl_error(CL_ERR_MALFORMED);
		}
		TRY(open_input(vm, args[1], args[2], &first, &first_reader));
		TRY(open_input(vm, args[3], args[4], &second, &second_reader));
		TRY(open_input(vm, args[5], args[6], &third, &third_reader));
		HAL_OUT(args[8], args[9], args[7],
			cl_hal_derive(hal, (cl_kdf_alg)args[0], &first, &second, &third, args[7], &out, &n_));
		return 0;
	case NATIVE_ENCRYPT:
	case NATIVE_DECRYPT:
		TRY(require_key(vm, args[0], KEY_TYPES_AES, NULL));
		if (args[3] != AES_BLOCK_SIZE || args[5] % AES_BLOCK_SIZE != 0) {
			return cl_error(CL_ERR_MALFORMED);
		}
		TRY(open_input(vm, args[2], args[3], &first, &first_reader));
		TRY(open_input(vm, args[4], args[5], &second, &second_reader));
		HAL_OUT(args[6], args[7], args[5],
			cl_hal_cipher(hal, args[0], (cl_cipher_alg)args[1],
				      number == NATIVE_ENCRYPT ? CL_ENCRYPT : CL_DECRYPT, &first, &second, &out, &n_));
		return 0;
	case NATIVE_ENCRYPT_AEAD:
	case NATIVE_DECRYPT_AEAD:
		/* The output's capacity comes before the tag (BP-8). */
		TRY(require_key(vm, args[0], KEY_TYPES_AES, NULL));
		if (args[3] != GCM_NONCE_SIZE || (number == NATIVE_DECRYPT_AEAD && args[7] < GCM_TAG_SIZE)) {
			return cl_error(CL_ERR_MALFORMED);
		}
		TRY(open_input(vm, args[2], args[3], &first, &first_reader));
		TRY(open_input(vm, args[4], args[5], &second, &second_reader));
		TRY(open_input(vm, args[6], args[7], &third, &third_reader));
		HAL_OUT(args[8], args[9],
			number == NATIVE_ENCRYPT_AEAD ? args[7] + GCM_TAG_SIZE : args[7] - GCM_TAG_SIZE,
			cl_hal_aead(hal, args[0], (cl_aead_alg)args[1],
				    number == NATIVE_ENCRYPT_AEAD ? CL_ENCRYPT : CL_DECRYPT, &first, &second, &third,
				    &out, &n_));
		return 0;
	default:
		return CL_TRAP_VM;
	}
}

/* Multi-part cryptography and randomness (BP-31, BP-32). */
static NOINLINE int multi_part(cl_vm *vm, uint16_t number, const uint32_t *args, uint32_t *result,
			       uint32_t struct_address)
{
	cl_hal *hal = vm->hal;
	cl_in input;
	reader_state reader;
	bool valid = false;
	int slot;
	(void)hal;
	(void)number;
	(void)result;
	(void)struct_address;
	switch (number) {
	case NATIVE_BEGIN_DIGEST:
		return begin(vm, args[0], CL_OP_DIGEST, 0, args[1], args[2]);
	case NATIVE_BEGIN_MAC:
		return begin(vm, args[0], CL_OP_MAC, args[1], args[2], args[3]);
	case NATIVE_BEGIN_SIGN:
		return begin(vm, args[0], CL_OP_SIGN, args[1], args[2], args[3]);
	case NATIVE_BEGIN_VERIFY:
		return begin(vm, args[0], CL_OP_VERIFY, args[1], args[2], args[3]);
	case NATIVE_UPDATE:
		TRY(require_operation(vm, args[0], &slot));
		TRY(open_input(vm, args[1], args[2], &input, &reader));
		return cl_status_result(cl_hal_op_update(hal, operation_context(vm, slot), &input));
	case NATIVE_FINISH:
		TRY(require_operation(vm, args[0], &slot));
		if (vm->op[slot].purpose == CL_OP_VERIFY) {
			return cl_error(CL_ERR_INVALID_STATE);
		}
		HAL_OUT(args[1], args[2], vm->op[slot].purpose == CL_OP_SIGN ? ECDSA_SIGNATURE_SIZE : SHA256_SIZE,
			cl_hal_op_finish(hal, operation_context(vm, slot), &out, &n_));
		/* The finish erased the context (HAL-26). */
		memset(&vm->op[slot], 0, sizeof vm->op[slot]);
		return 0;
	case NATIVE_FINISH_VERIFY:
		TRY(require_operation(vm, args[0], &slot));
		if (vm->op[slot].purpose != CL_OP_VERIFY) {
			return cl_error(CL_ERR_INVALID_STATE);
		}
		TRY(open_input(vm, args[1], args[2], &input, &reader));
		TRY(cl_status_result(cl_hal_op_finish_verify(hal, operation_context(vm, slot), &input, &valid)));
		memset(&vm->op[slot], 0, sizeof vm->op[slot]);
		*result = valid;
		return 0;
	case NATIVE_CANCEL:
		TRY(require_operation(vm, args[0], &slot));
		drop_operation(vm, slot);
		return 0;
	case NATIVE_RANDOM_FILL:
		HAL_OUT(args[0], args[1], args[1], cl_hal_random(hal, &out));
		*result = args[1];
		return 0;
	default:
		return CL_TRAP_VM;
	}
}

/* CBOR, BER-TLV and DER (BP-34 to BP-46). */
static NOINLINE int codecs(cl_vm *vm, uint16_t number, const uint32_t *args, uint32_t *result, uint32_t struct_address)
{
	cl_hal *hal = vm->hal;
	int outcome;
	cl_byte_source source;
	uint8_t head[16];
	uint32_t size = 0;
	uint32_t content_start = 0;
	uint32_t value = 0;
	(void)hal;
	(void)number;
	(void)result;
	(void)struct_address;
	switch (number) {
	case NATIVE_CBOR_VALIDATE:
	case NATIVE_CBOR_SKIP:
		TRY(cl_source_open(&source, vm, args[0], args[1]));
		outcome = cl_source_close(&source, number == NATIVE_CBOR_VALIDATE ? cl_cbor_validate(&source, &size)
										  : cl_cbor_skip(&source, &size));
		*result = size;
		return outcome;
	case NATIVE_CBOR_HEAD: {
		cl_cbor_head cbor_head;
		TRY(cl_source_open(&source, vm, args[0], args[1]));
		TRY(cl_source_close(&source, cl_cbor_read_head(&source, 0, &cbor_head)));
		if (cbor_head.argument > UINT32_MAX) {
			return cl_error(CL_ERR_UNSUPPORTED);
		}
		value = (uint32_t)cbor_head.argument;
		/* CborHead {major, argument, size}, as the VM lays structs out. */
		uint8_t fields[9] = {(uint8_t)cbor_head.major,       (uint8_t)value,
				     (uint8_t)(value >> 8),          (uint8_t)(value >> 16),
				     (uint8_t)(value >> 24),         (uint8_t)cbor_head.size,
				     (uint8_t)(cbor_head.size >> 8), (uint8_t)(cbor_head.size >> 16),
				     (uint8_t)(cbor_head.size >> 24)};
		return cl_write(vm, struct_address, fields, sizeof fields);
	}
	case NATIVE_CBOR_WRITE_HEAD:
		if (args[0] == CL_CBOR_SIMPLE && !cl_cbor_is_simple_value(args[1])) {
			return cl_error(CL_ERR_MALFORMED);
		}
		size = cl_cbor_write_head((cl_cbor_major)args[0], args[1], head);
		TRY(emit(vm, args[2], args[3], head, size, 0, 0, 0));
		*result = size;
		return 0;
	case NATIVE_CBOR_WRITE_INT:
		/* The argument of a negative integer n is -1 - n, which is ~n. */
		size = (args[0] & INT32_SIGN) != 0 ? cl_cbor_write_head(CL_CBOR_NEGATIVE, ~args[0], head)
						   : cl_cbor_write_head(CL_CBOR_UNSIGNED, args[0], head);
		TRY(emit(vm, args[1], args[2], head, size, 0, 0, 0));
		*result = size;
		return 0;
	case NATIVE_CBOR_WRITE_STRING:
		if (args[0] != CL_CBOR_BYTES && args[0] != CL_CBOR_TEXT) {
			return cl_error(CL_ERR_MALFORMED);
		}
		if (args[0] == CL_CBOR_TEXT) {
			TRY(cl_source_open(&source, vm, args[1], args[2]));
			TRY(cl_source_close(&source,
					    cl_utf8_is_valid(&source, 0, args[2]) ? 0 : cl_error(CL_ERR_MALFORMED)));
		}
		size = cl_cbor_write_head((cl_cbor_major)args[0], args[2], head);
		TRY(emit(vm, args[3], args[4], head, size, args[1], args[2], 0));
		*result = size + args[2];
		return 0;
	case NATIVE_CBOR_WRITE_BOOL:
		head[0] = args[0] != 0 ? CBOR_TRUE : CBOR_FALSE;
		TRY(emit(vm, args[1], args[2], head, 1, 0, 0, 0));
		*result = 1;
		return 0;
	case NATIVE_TLV_HEAD: {
		tlv_head tlv;
		TRY(cl_source_open(&source, vm, args[0], args[1]));
		TRY(cl_source_close(&source, read_tlv_head(&source, 0, source.length, &tlv)));
		/* TlvHead {tag, class, constructed, length, size}, as the VM lays structs out. */
		uint8_t fields[14] = {(uint8_t)tlv.tag,
				      (uint8_t)(tlv.tag >> 8),
				      (uint8_t)(tlv.tag >> 16),
				      (uint8_t)(tlv.tag >> 24),
				      tlv.tag_class,
				      tlv.constructed ? 1 : 0,
				      (uint8_t)tlv.length,
				      (uint8_t)(tlv.length >> 8),
				      (uint8_t)(tlv.length >> 16),
				      (uint8_t)(tlv.length >> 24),
				      (uint8_t)tlv.size,
				      (uint8_t)(tlv.size >> 8),
				      (uint8_t)(tlv.size >> 16),
				      (uint8_t)(tlv.size >> 24)};
		return cl_write(vm, struct_address, fields, sizeof fields);
	}
	case NATIVE_TLV_SKIP: {
		tlv_head tlv;
		TRY(cl_source_open(&source, vm, args[0], args[1]));
		TRY(cl_source_close(&source, read_tlv_head(&source, 0, source.length, &tlv)));
		*result = tlv.size + tlv.length;
		return 0;
	}
	case NATIVE_TLV_VALIDATE:
		TRY(cl_source_open(&source, vm, args[0], args[1]));
		outcome = cl_source_close(&source, validate_tlv(&source, &size));
		*result = size;
		return outcome;
	case NATIVE_DER_WRITE_HEAD:
		TRY(write_der_head(args[0], args[1], head, &size));
		TRY(emit(vm, args[2], args[3], head, size, 0, 0, 0));
		*result = size;
		return 0;
	case NATIVE_DER_WRITE_INTEGER:
	case NATIVE_DER_INTEGER_SIZE:
		TRY(cl_source_open(&source, vm, args[0], args[1]));
		TRY(cl_source_close(&source, write_der_integer_head(&source, head, &size, &content_start)));
		value = size + (args[1] - content_start);
		if (number == NATIVE_DER_INTEGER_SIZE) {
			*result = value;
			return 0;
		}
		TRY(emit(vm, args[2], args[3], head, size, args[0] + content_start, args[1] - content_start, 0));
		*result = value;
		return 0;
	default:
		return CL_TRAP_VM;
	}
}

#ifdef CL_TEST_CATALOG
/* The test-only catalog (V-33). */
static NOINLINE int test_catalog(cl_vm *vm, uint16_t number, const uint32_t *args, uint32_t *result,
				 uint32_t struct_address)
{
	cl_hal *hal = vm->hal;
	uint32_t kind = 0;
	uint32_t value = 0;
	(void)hal;
	(void)number;
	(void)result;
	(void)struct_address;
	switch (number) {
	case NATIVE_TEST_RESOURCE_CREATE:
		return cl_status_result(cl_hal_test_resource_create(hal, args[0], args[1]));
	case NATIVE_TEST_RESOURCE_DELETE:
		TRY(cl_status_result(cl_hal_test_resource_get(hal, args[0], &kind, &value)));
		return cl_status_result(cl_hal_test_resource_delete(hal, args[0]));
	case NATIVE_TEST_RESOURCE_READ:
		TRY(cl_status_result(cl_hal_test_resource_get(hal, args[0], &kind, &value)));
		if (kind != TEST_RESOURCE_COUNTER) {
			return cl_error(CL_ERR_WRONG_RESOURCE);
		}
		*result = value;
		return 0;
	case NATIVE_TEST_RESOURCE_WRITE:
		TRY(cl_status_result(cl_hal_test_resource_get(hal, args[0], &kind, &value)));
		if (kind != TEST_RESOURCE_COUNTER) {
			return cl_error(CL_ERR_WRONG_RESOURCE);
		}
		return cl_status_result(cl_hal_test_resource_set(hal, args[0], args[1]));
	case NATIVE_TEST_SIGN:
		TRY(cl_status_result(cl_hal_test_resource_get(hal, args[0], &kind, &value)));
		if (kind != TEST_RESOURCE_KEY) {
			return cl_error(CL_ERR_WRONG_RESOURCE);
		}
		TRY(emit(vm, args[3], args[4], NULL, 0, args[1], args[2], TEST_SIGN_MASK));
		*result = args[2];
		return 0;
	default:
		return CL_TRAP_VM;
	}
}

#endif

static int dispatch(cl_vm *vm, uint16_t number, const uint32_t *args, uint32_t *result, uint32_t struct_address)
{
	if (number <= NATIVE_KEY_DELETE) {
		return keys(vm, number, args, result, struct_address);
	}
	if (number <= NATIVE_DECRYPT || (number >= NATIVE_SIGN_DIGEST && number <= NATIVE_DECRYPT_AEAD)) {
		return one_shot(vm, number, args, result, struct_address);
	}
	if (number <= NATIVE_RANDOM_FILL) {
		return multi_part(vm, number, args, result, struct_address);
	}
	if (number <= NATIVE_CBOR_WRITE_BOOL) {
		return codecs(vm, number, args, result, struct_address);
	}
#ifdef CL_TEST_CATALOG
	if (number >= NATIVE_TEST_RESOURCE_CREATE) {
		return test_catalog(vm, number, args, result, struct_address);
	}
#endif
	return CL_TRAP_VM;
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
	uint32_t cells = 0;
	uint32_t view_bytes = 0;
	char result_kind = parameters[parameter_count];
	for (uint32_t i = 0; i < parameter_count; i++) {
		cells += parameters[i] == PARAMETER_VIEW ? 2U : 1U;
	}
	if (result_kind == RESULT_STRUCT) {
		cells++;
	}
	uint32_t args[MAX_ARGUMENT_CELLS];
	for (uint32_t i = cells; i-- > 0;) {
		TRY(cl_pop(vm, &args[i]));
	}
	for (uint32_t i = 0, cell = 0; i < parameter_count; i++) {
		if (parameters[i] == PARAMETER_VIEW) {
			view_bytes += args[cell + 1];
			cell += 2;
		} else {
			cell++;
		}
	}
	TRY(cl_charge(vm, NATIVE_CHARGE + cl_blocks(view_bytes)));
	uint32_t result = 0;
	int outcome = dispatch(vm, number, args, &result, result_kind == RESULT_STRUCT ? args[cells - 1] : 0);
	if (cl_is_error(outcome)) {
		vm->out_cat = CATEGORY_PLATFORM;
		vm->out_code = (uint16_t)(outcome & 0xFFFF);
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
