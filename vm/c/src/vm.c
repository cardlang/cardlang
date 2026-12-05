/*
 * vm.c - the CardLang VM: loader, interpreter loop, memory, calls, outcomes, traps and entry points.
 *
 * A port of the Python VM's src/cardlang/pyvm/vm.py, instruction for instruction (bytecode version 1, vm/bytecode.md).
 * The interpreter is one loop in one function, with no recursion (VEX-19); a trap leaves the loop through a single
 * exit, never through longjmp (VEX-39). Every multi-byte value is decoded byte by byte (V-13).
 */
#include <string.h>
#include "vm_internal.h"

/* The return address of the entry function's frame: when that frame ends, the entry ends. */
#define NO_RETURN_ADDRESS 0xFFFFFFFFu
/* The function index of an entry that the program doesn't have (IMG-5). */
#define NO_ENTRY          0xFFFFu
/* The longest a region can be: the offset bits of an address (VEX-11). */
#define MAX_REGION_SIZE   0x1FFFFFFFu
#define CELL_SIZE         4u
#define BITS_PER_BYTE     8u
/* The budget charges one unit for every started block of this many bytes (BC-35). */
#define BLOCK_SIZE        16u
/* The category of an outcome that is a platform error (BC-2). */
#define CATEGORY_PLATFORM 2u

/* A frame: the return address and the caller's frame pointer, then the parameters and the locals (BC-24). */
enum {
	FRAME_RETURN_ADDRESS = 0,
	FRAME_CALLER = 4,
	FRAME_HEADER = 8
};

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
#define IMPORT_SIZE  2u

/* The entries, in the order of the header (IMG-5). */
enum {
	ENTRY_COMMAND = 0,
	ENTRY_INSTALL = 1,
	ENTRY_SESSION_START = 2,
	ENTRY_SELECT = 3,
	ENTRY_COUNT = 4
};

/* A function's payload (IMG-6): only a scalar comes back as a cell. */
enum {
	PAYLOAD_SCALAR = 1
};

static uint16_t get_le16(const uint8_t *bytes)
{
	return (uint16_t)(bytes[0] | (bytes[1] << 8));
}
static uint32_t get_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}
static void put_le32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* The width of each type code in bytes (BC-3, BC-4). */
static const uint8_t TYPE_WIDTHS[6] = {1, 2, 4, 1, 2, 4};
static bool is_signed_type(unsigned type)
{
	return type >= CL_T_I8;
}

/* The normalized cell of a value of type, zero- or sign-extended. */
static uint32_t normalize(int64_t value, unsigned type)
{
	unsigned bits = BITS_PER_BYTE * TYPE_WIDTHS[type];
	uint64_t mask = bits == 32 ? 0xFFFFFFFFu : ((1ull << bits) - 1u);
	uint64_t low = (uint64_t)value & mask;
	if (is_signed_type(type) && bits < 32 && (low >> (bits - 1)) & 1u) {
		low |= ~mask;
	}
	return (uint32_t)low;
}
/* The mathematical value of a normalized cell of type. */
static int64_t value_of(uint32_t cell, unsigned type)
{
	return is_signed_type(type) ? (int64_t)(int32_t)cell : (int64_t)cell;
}
static bool fits_type(int64_t value, unsigned type)
{
	unsigned bits = BITS_PER_BYTE * TYPE_WIDTHS[type];
	if (is_signed_type(type)) {
		return value >= -(int64_t)(1ll << (bits - 1)) && value <= (int64_t)((1ll << (bits - 1)) - 1);
	}
	return value >= 0 && (uint64_t)value <= ((bits == 32) ? 0xFFFFFFFFull : ((1ull << bits) - 1u));
}

uint32_t cl_blocks(uint32_t bytes)
{
	return (bytes + BLOCK_SIZE - 1u) / BLOCK_SIZE;
}

int cl_charge(cl_vm *vm, uint32_t units)
{
	if (vm->budget < units) {
		return CL_TRAP_EXHAUSTED;
	}
	vm->budget -= units;
	return 0;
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

/* A direct pointer to length bytes of a RAM or CONST region, or NULL for PERSISTENT or out of range (VEX-7). */
uint8_t *cl_region(cl_vm *vm, uint32_t address, uint32_t length, bool writing)
{
	uint32_t offset = CL_OFF(address);
	switch (CL_TAG(address)) {
	case CL_R_CONST:
		if (writing || offset > vm->const_size || length > vm->const_size - offset) {
			return NULL;
		}
		return (uint8_t *)(uintptr_t)(vm->image + vm->const_off + offset);
	case CL_R_SESSION:
		return (offset <= vm->session_size && length <= vm->session_size - offset) ? vm->session + offset
											   : NULL;
	case CL_R_STACK:
		return (offset <= vm->stack_size && length <= vm->stack_size - offset) ? vm->stack + offset : NULL;
	case CL_R_REQUEST:
		if (writing || vm->request == NULL || offset > vm->request_len || length > vm->request_len - offset) {
			return NULL;
		}
		return (uint8_t *)(uintptr_t)(vm->request + offset);
	case CL_R_RESPONSE:
		return (vm->response && offset <= vm->response_cap && length <= vm->response_cap - offset)
			       ? vm->response + offset
			       : NULL;
	default:
		return NULL;
	}
}

int cl_read(cl_vm *vm, uint32_t address, uint8_t *destination, uint32_t length)
{
	if (CL_TAG(address) == CL_R_PERSISTENT) {
		/* Persistent data moves through the HAL; in chunks, as through the bounce buffer (VEX-34). */
		uint32_t done = 0;
		while (done < length) {
			uint32_t chunk_length = length - done < CL_BOUNCE ? length - done : CL_BOUNCE;
			int trap = cl_hal_trap(cl_hal_read(vm->hal, CL_OFF(address) + done, vm->bounce, chunk_length));
			if (trap) {
				return trap;
			}
			memcpy(destination + done, vm->bounce, chunk_length);
			done += chunk_length;
		}
		memset(vm->bounce, 0, CL_BOUNCE);
		return 0;
	}
	const uint8_t *bytes = cl_region(vm, address, length, false);
	if (bytes == NULL) {
		return CL_TRAP_VM;
	}
	memmove(destination, bytes, length);
	return 0;
}

/* Writes length bytes from source, in RAM. Into PERSISTENT, one atomic update (VEX-28). */
int cl_write(cl_vm *vm, uint32_t address, const uint8_t *source, uint32_t length)
{
	if (CL_TAG(address) == CL_R_PERSISTENT) {
		int trap = cl_hal_trap(cl_hal_update_begin(vm->hal, CL_OFF(address), length));
		if (trap) {
			return trap;
		}
		vm->atomic = 1;
		for (uint32_t done = 0; done < length;) {
			uint32_t chunk_length = length - done < CL_BOUNCE ? length - done : CL_BOUNCE;
			trap = cl_hal_trap(
				cl_hal_update_write(vm->hal, CL_OFF(address) + done, source + done, chunk_length));
			if (trap) {
				return trap;
			}
			done += chunk_length;
		}
		trap = cl_hal_trap(cl_hal_update_end(vm->hal));
		vm->atomic = 0;
		return trap;
	}
	uint8_t *bytes = cl_region(vm, address, length, true);
	if (bytes == NULL) {
		return CL_TRAP_VM;
	}
	memmove(bytes, source, length);
	return 0;
}

/* Writes a pattern, count times (FILL, ZERO, WIPE): one atomic update into PERSISTENT. */
static int write_pattern(cl_vm *vm, uint32_t address, const uint8_t *pattern, uint32_t pattern_length, uint32_t count)
{
	uint64_t wide_total = (uint64_t)pattern_length * count;
	if (wide_total > MAX_REGION_SIZE) {
		return CL_TRAP_VM;
	}
	uint32_t total = (uint32_t)wide_total;
	if (CL_TAG(address) == CL_R_PERSISTENT) {
		int trap = cl_hal_trap(cl_hal_update_begin(vm->hal, CL_OFF(address), total));
		if (trap) {
			return trap;
		}
		vm->atomic = 1;
		uint8_t chunk[64];
		/* Whole patterns only, so that each chunk starts with the pattern's first byte. */
		uint32_t chunk_size = (uint32_t)(sizeof chunk / pattern_length) * pattern_length;
		for (uint32_t i = 0; i < chunk_size; i++) {
			chunk[i] = pattern[i % pattern_length];
		}
		for (uint32_t done = 0; done < total;) {
			uint32_t chunk_length = total - done < chunk_size ? total - done : chunk_size;
			trap = cl_hal_trap(cl_hal_update_write(vm->hal, CL_OFF(address) + done, chunk, chunk_length));
			if (trap) {
				return trap;
			}
			done += chunk_length;
		}
		trap = cl_hal_trap(cl_hal_update_end(vm->hal));
		vm->atomic = 0;
		return trap;
	}
	uint8_t *bytes = cl_region(vm, address, total, true);
	if (bytes == NULL) {
		return CL_TRAP_VM;
	}
	for (uint32_t i = 0; i < total; i++) {
		bytes[i] = pattern[i % pattern_length];
	}
	return 0;
}

/* Copies length bytes, even if source and destination overlap (VEX-15). */
static int copy_bytes(cl_vm *vm, uint32_t destination, uint32_t source, uint32_t length)
{
	bool to_persistent = CL_TAG(destination) == CL_R_PERSISTENT;
	bool from_persistent = CL_TAG(source) == CL_R_PERSISTENT;
	if (to_persistent && from_persistent) {
		return cl_hal_trap(cl_hal_copy(vm->hal, CL_OFF(destination), CL_OFF(source), length));
	}
	if (to_persistent) {
		/* From RAM or CONST. */
		const uint8_t *bytes = cl_region(vm, source, length, false);
		return bytes ? cl_write(vm, destination, bytes, length) : CL_TRAP_VM;
	}
	uint8_t *bytes = cl_region(vm, destination, length, true);
	if (bytes == NULL) {
		return CL_TRAP_VM;
	}
	/* A memmove for RAM to RAM, and chunks from PERSISTENT. */
	return cl_read(vm, source, bytes, length);
}

static int load_scalar(cl_vm *vm, uint32_t address, unsigned type, uint32_t *cell)
{
	uint8_t bytes[CELL_SIZE] = {0};
	int trap = cl_read(vm, address, bytes, TYPE_WIDTHS[type]);
	if (trap) {
		return trap;
	}
	*cell = normalize((int64_t)get_le32(bytes), type);
	return 0;
}

static int store_scalar(cl_vm *vm, uint32_t address, unsigned type, uint32_t cell)
{
	uint8_t bytes[CELL_SIZE];
	put_le32(bytes, cell);
	return cl_write(vm, address, bytes, TYPE_WIDTHS[type]);
}

/* The operand stack (BC-23). */
int cl_push(cl_vm *vm, uint32_t cell)
{
	if (vm->sp > vm->stack_size - CELL_SIZE) {
		return CL_TRAP_VM;
	}
	put_le32(vm->stack + vm->sp, cell);
	vm->sp += CELL_SIZE;
	return 0;
}
int cl_pop(cl_vm *vm, uint32_t *cell)
{
	if (vm->sp < CELL_SIZE) {
		return CL_TRAP_VM;
	}
	vm->sp -= CELL_SIZE;
	*cell = get_le32(vm->stack + vm->sp);
	return 0;
}

/* An entry of the image's function table (IMG-6). */
typedef struct {
	uint32_t code_offset;
	uint32_t frame_size;
	uint8_t argument_count;
	uint8_t payload;
	uint16_t operand_base;
} function_entry;

static function_entry read_function(const cl_vm *vm, uint16_t index)
{
	const uint8_t *bytes = vm->image + vm->func_off + FUNCTION_ENTRY_SIZE * index;
	function_entry function = {get_le32(bytes + FUNCTION_CODE), get_le32(bytes + FUNCTION_FRAME_SIZE),
				   bytes[FUNCTION_ARGUMENT_COUNT], bytes[FUNCTION_PAYLOAD],
				   get_le16(bytes + FUNCTION_OPERAND_BASE)};
	return function;
}

/* The function whose code contains pc: code offsets increase with the index (IMG-11). */
static uint16_t function_at(const cl_vm *vm, uint32_t pc)
{
	uint16_t low = 0;
	uint16_t high = (uint16_t)(vm->func_count - 1u);
	while (low < high) {
		uint16_t middle = (uint16_t)((low + high + 1u) / 2u);
		if (read_function(vm, middle).code_offset <= pc) {
			low = middle;
		} else {
			high = (uint16_t)(middle - 1u);
		}
	}
	return low;
}

cl_load_status cl_vm_load(cl_vm *vm, const cl_config *cfg, const uint8_t *image, uint32_t size, cl_hal *hal)
{
	memset(vm, 0, sizeof *vm);
	if (size < CL_IMAGE_HEADER || memcmp(image + HEADER_MAGIC, IMAGE_MAGIC, MAGIC_SIZE) != 0 ||
	    get_le16(image + HEADER_FORMAT) != IMAGE_FORMAT) {
		return CL_LOAD_FORMAT;
	}
	if (image[HEADER_PROFILE] != BASE_PROFILE ||
	    (image[HEADER_BINDING] != ANY_BINDING && image[HEADER_BINDING] != cfg->binding)) {
		return CL_LOAD_PROFILE;
	}
	uint32_t persistent = get_le32(image + HEADER_PERSISTENT_SIZE);
	uint32_t session = get_le32(image + HEADER_SESSION_SIZE);
	uint32_t stack = get_le32(image + HEADER_STACK_NEED);
	uint32_t max_atomic = get_le32(image + HEADER_MAX_ATOMIC);
	uint16_t function_count = get_le16(image + HEADER_FUNCTION_COUNT);
	uint16_t import_count = get_le16(image + HEADER_IMPORT_COUNT);
	uint32_t functions_offset = get_le32(image + HEADER_FUNCTIONS_OFFSET);
	uint32_t imports_offset = get_le32(image + HEADER_IMPORTS_OFFSET);
	uint32_t const_offset = get_le32(image + HEADER_CONST_OFFSET);
	uint32_t const_size = get_le32(image + HEADER_CONST_SIZE);
	uint32_t code_offset = get_le32(image + HEADER_CODE_OFFSET);
	uint32_t code_size = get_le32(image + HEADER_CODE_SIZE);
	if (get_le32(image + HEADER_IMAGE_SIZE) != size || function_count == 0) {
		return CL_LOAD_LAYOUT;
	}
	if (functions_offset > size || (uint64_t)FUNCTION_ENTRY_SIZE * function_count > size - functions_offset ||
	    imports_offset > size || (uint64_t)IMPORT_SIZE * import_count > size - imports_offset ||
	    const_offset > size || const_size > size - const_offset || code_offset > size ||
	    code_size > size - code_offset) {
		return CL_LOAD_LAYOUT;
	}
	for (int entry = 0; entry < ENTRY_COUNT; entry++) {
		uint16_t index = get_le16(image + HEADER_ENTRIES + 2 * entry);
		if (index != NO_ENTRY && index >= function_count) {
			return CL_LOAD_LAYOUT;
		}
		vm->entry[entry] = index;
	}
	if (vm->entry[ENTRY_COMMAND] == NO_ENTRY) {
		return CL_LOAD_LAYOUT;
	}
	if (session > cfg->session_size || stack > cfg->stack_size) {
		return CL_LOAD_AREAS;
	}
	if (cfg->ops == NULL || cfg->ops_size < CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE ||
	    (uintptr_t)cfg->ops % CL_HAL_OP_CTX_ALIGN != 0) {
		/* HAL-27 */
		return CL_LOAD_AREAS;
	}
	if (persistent > cl_hal_storage_size(hal)) {
		return CL_LOAD_STORAGE;
	}
	if (max_atomic > cl_hal_atomic_capacity(hal)) {
		return CL_LOAD_ATOMIC;
	}
	for (uint16_t i = 0; i < import_count; i++) {
		if (!cl_native_known(get_le16(image + imports_offset + IMPORT_SIZE * i), cfg->test_natives)) {
			return CL_LOAD_NATIVE;
		}
	}
	vm->image = image;
	vm->image_size = size;
	vm->code_off = code_offset;
	vm->code_size = code_size;
	vm->const_off = const_offset;
	vm->const_size = const_size;
	vm->func_off = functions_offset;
	vm->func_count = function_count;
	for (uint16_t i = 0; i < function_count; i++) {
		function_entry function = read_function(vm, i);
		if (function.code_offset > code_size ||
		    (i > 0 && function.code_offset < read_function(vm, (uint16_t)(i - 1u)).code_offset)) {
			return CL_LOAD_LAYOUT;
		}
	}
	vm->session = cfg->session;
	vm->session_size = session;
	vm->stack = cfg->stack;
	vm->stack_size = cfg->stack_size;
	vm->budget_cfg = cfg->budget;
	vm->hal = hal;
	vm->ops = (uint8_t *)cfg->ops;
	memset(vm->ops, 0, CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE);
	vm->state = CL_STATE_NOT_INSTALLED;
	return CL_LOAD_OK;
}

/* The opcodes (vm/bytecode.md section 2), by the names of src/cardlang/bytecode/isa.py. */
enum {
	/* 2.1 constants and stack */
	OP_PUSH_B = 0x01,
	OP_PUSH_H = 0x02,
	OP_PUSH_W = 0x03,
	OP_DUP = 0x04,
	OP_DROP = 0x05,
	OP_SWAP = 0x06,
	OP_OVER = 0x07,
	OP_DUP2 = 0x08,
	OP_DROP2 = 0x09,
	/* 2.2 scalar memory, region known */
	OP_LDF = 0x10,
	OP_STF = 0x11,
	OP_LDS = 0x12,
	OP_STS = 0x13,
	OP_LDC = 0x14,
	OP_LDP = 0x15,
	OP_STP = 0x16,
	/* 2.3 addresses */
	OP_ADDR = 0x18,
	OP_INDEX = 0x19,
	OP_INDEXV = 0x1A,
	OP_FIELD = 0x1B,
	/* 2.4 indirect */
	OP_LDI = 0x20,
	OP_STI = 0x21,
	/* 2.5 views */
	OP_VIEW = 0x24,
	OP_SLICE = 0x25,
	/* 2.6 blocks */
	OP_COPY = 0x28,
	OP_COPYV = 0x29,
	OP_FILL = 0x2A,
	OP_FILLB = 0x2B,
	OP_ZERO = 0x2C,
	OP_WIPE = 0x2D,
	OP_WIPEV = 0x2E,
	OP_EQUAL = 0x2F,
	OP_COMPARE = 0x30,
	OP_ENCODE = 0x31,
	OP_DECODE = 0x32,
	/* 2.7 arithmetic, logic, comparison, conversion */
	OP_ADD = 0x40,
	OP_SUB = 0x41,
	OP_MUL = 0x42,
	OP_DIV = 0x43,
	OP_REM = 0x44,
	OP_NEG = 0x45,
	OP_WADD = 0x46,
	OP_WSUB = 0x47,
	OP_WMUL = 0x48,
	OP_CADD = 0x49,
	OP_CSUB = 0x4A,
	OP_CMUL = 0x4B,
	OP_CDIV = 0x4C,
	OP_CREM = 0x4D,
	OP_CNEG = 0x4E,
	OP_AND = 0x50,
	OP_OR = 0x51,
	OP_XOR = 0x52,
	OP_INV = 0x53,
	OP_SHL = 0x54,
	OP_SHR = 0x55,
	OP_EQ = 0x56,
	OP_NE = 0x57,
	OP_LT = 0x58,
	OP_LE = 0x59,
	OP_GT = 0x5A,
	OP_GE = 0x5B,
	OP_BNOT = 0x5C,
	OP_CCONVERT = 0x5D,
	OP_TRUNC = 0x5E,
	/* 2.8 control */
	OP_JMP = 0x60,
	OP_JZ = 0x61,
	OP_JNZ = 0x62,
	OP_SWITCH = 0x63,
	/* 2.9 calls and outcomes */
	OP_CALL = 0x68,
	OP_RET = 0x69,
	OP_RETV = 0x6A,
	OP_ERR = 0x6B,
	OP_FWD = 0x6C,
	OP_JERR = 0x6D,
	OP_JERRIS = 0x6E,
	OP_JERRCAT = 0x6F,
	OP_ERRCODE = 0x70,
	OP_ERRGET = 0x71,
	OP_ERRRAISE = 0x72,
	/* 2.10 transactions */
	OP_TXN_BEGIN = 0x74,
	OP_TXN_COMMIT = 0x75,
	OP_TXN_ABORT = 0x76,
	/* 2.11 natives */
	OP_NATIVE = 0x78,
	/* 2.12 short forms */
	OP_LDF8 = 0x80,
	OP_STF8 = 0x81,
	OP_LDFW = 0x82,
	OP_STFW = 0x83,
	OP_ADDRF = 0x84,
	OP_SLICEF = 0x85,
	OP_PUSH0 = 0x86,
	OP_PUSH1 = 0x87,
	OP_JMP8 = 0x88,
	OP_JZ8 = 0x89,
	OP_JNZ8 = 0x8A,
	OP_JERR8 = 0x8B,
	/* 2.13 more short forms */
	OP_LDFB = 0x8C,
	OP_STFB = 0x8D,
	OP_ADDRH = 0x8E,
	OP_JEQI8 = 0x8F,
	OP_JNEI8 = 0x90,
	OP_JLTI8 = 0x91,
	OP_JLEI8 = 0x92,
	OP_JGTI8 = 0x93,
	OP_JGEI8 = 0x94,
	OP_SLICEFK = 0x95,
};

/* Instruction fetch: operands are read relative to the instruction's start. */
#define OP8(k)  (code[pc + (k)])
#define OP16(k) get_le16(code + pc + (k))
#define OP32(k) get_le32(code + pc + (k))
#define TRY(expr)                                                                                                      \
	do {                                                                                                           \
		int t_ = (expr);                                                                                       \
		if (t_) {                                                                                              \
			trap = t_;                                                                                     \
			goto trapped;                                                                                  \
		}                                                                                                      \
	} while (0)
#define POP(v)  TRY(cl_pop(vm, &(v)))
#define PUSH(v) TRY(cl_push(vm, (v)))

/* Ends the current frame (BC-26). Returns true when the entry frame ended; then *out holds the result. */
static int leave(cl_vm *vm, uint8_t cat, uint16_t code, bool has_value, uint32_t value, bool *ended, cl_result *out)
{
	function_entry f = read_function(vm, function_at(vm, vm->pc));
	if (vm->fp > vm->stack_size || f.frame_size > vm->stack_size - vm->fp) {
		return CL_TRAP_VM;
	}
	uint32_t ret_pc = get_le32(vm->stack + vm->fp), caller_fp = get_le32(vm->stack + vm->fp + 4);
	memset(vm->stack + vm->fp, 0, f.frame_size); /* erase the frame (BC-28, PLT-35) */
	vm->sp = vm->fp;
	vm->out_cat = cat;
	vm->out_code = code;
	if (ret_pc == NO_RETURN_ADDRESS) {
		*ended = true;
		out->kind = cat == 0 ? CL_RESULT_OK : CL_RESULT_ERR;
		out->category = cat;
		out->code = code;
		out->has_count = cat == 0 && has_value;
		out->count = value;
		return 0;
	}
	vm->fp = caller_fp;
	vm->pc = ret_pc;
	if (f.payload == PAYLOAD_SCALAR) {
		return cl_push(vm, cat == 0 ? value : 0u);
	}
	return 0;
}

static cl_result run(cl_vm *vm, uint16_t findex, const uint32_t *cells, uint32_t ncells)
{
	cl_result out = {0};
	int trap = 0;
	function_entry f = read_function(vm, findex);
	if (f.frame_size > vm->stack_size || 8u + 4u * ncells > f.frame_size) {
		trap = CL_TRAP_VM;
		goto trapped;
	}
	vm->fp = 0;
	put_le32(vm->stack, NO_RETURN_ADDRESS);
	put_le32(vm->stack + 4, 0);
	for (uint32_t i = 0; i < ncells; i++) {
		put_le32(vm->stack + 8 + 4 * i, cells[i]);
	}
	memset(vm->stack + 8 + 4 * ncells, 0, f.frame_size - 8 - 4 * ncells);
	vm->sp = f.operand_base;
	vm->pc = f.code_offset;
	vm->budget = vm->budget_cfg;
	vm->out_cat = 0;
	vm->out_code = 0;
	const uint8_t *code = vm->image + vm->code_off;

	for (;;) {
		uint32_t pc = vm->pc;
		if (pc >= vm->code_size) {
			trap = CL_TRAP_VM;
			goto trapped;
		}
		TRY(cl_charge(vm, 1));
		uint8_t op = code[pc];
		uint32_t a = 0, b = 0, c = 0, d = 0, x = 0;
		switch (op) {
		/* 2.1 constants and stack */
		case OP_PUSH_B:
			PUSH(OP8(1));
			vm->pc = pc + 2;
			break;
		case OP_PUSH_H:
			PUSH(OP16(1));
			vm->pc = pc + 3;
			break;
		case OP_PUSH_W:
			PUSH(OP32(1));
			vm->pc = pc + 5;
			break;
		case OP_PUSH0:
			PUSH(0);
			vm->pc = pc + 1;
			break; /* PUSH0 */
		case OP_PUSH1:
			PUSH(1);
			vm->pc = pc + 1;
			break; /* PUSH1 */
		case OP_DUP:
			POP(a);
			PUSH(a);
			PUSH(a);
			vm->pc = pc + 1;
			break; /* DUP */
		case OP_DROP:
			POP(a);
			vm->pc = pc + 1;
			break; /* DROP */
		case OP_SWAP:
			POP(b);
			POP(a);
			PUSH(b);
			PUSH(a);
			vm->pc = pc + 1;
			break;
		case OP_OVER:
			POP(b);
			POP(a);
			PUSH(a);
			PUSH(b);
			PUSH(a);
			vm->pc = pc + 1;
			break;
		case OP_DUP2:
			POP(b);
			POP(a);
			PUSH(a);
			PUSH(b);
			PUSH(a);
			PUSH(b);
			vm->pc = pc + 1;
			break;
		case OP_DROP2:
			POP(a);
			POP(a);
			vm->pc = pc + 1;
			break;
		/* 2.2 scalar memory, region known (and the short frame forms of 2.12) */
		case OP_LDF:
			TRY(load_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP16(2)), OP8(1), &x));
			PUSH(x);
			vm->pc = pc + 4;
			break;
		case OP_LDF8:
			TRY(load_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(2)), OP8(1), &x));
			PUSH(x);
			vm->pc = pc + 3;
			break;
		case OP_LDFW:
			TRY(load_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(1)), CL_T_U32, &x));
			PUSH(x);
			vm->pc = pc + 2;
			break;
		case OP_LDFB:
			TRY(load_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(1)), CL_T_U8, &x));
			PUSH(x);
			vm->pc = pc + 2;
			break; /* LDFB */
		case OP_STF:
			POP(x);
			TRY(store_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP16(2)), OP8(1), x));
			vm->pc = pc + 4;
			break;
		case OP_STF8:
			POP(x);
			TRY(store_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(2)), OP8(1), x));
			vm->pc = pc + 3;
			break;
		case OP_STFW:
			POP(x);
			TRY(store_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(1)), CL_T_U32, x));
			vm->pc = pc + 2;
			break;
		case OP_STFB:
			POP(x);
			TRY(store_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(1)), CL_T_U8, x));
			vm->pc = pc + 2;
			break; /* STFB */
		case OP_LDS:
			TRY(load_scalar(vm, CL_ADDR(CL_R_SESSION, OP32(2)), OP8(1), &x));
			PUSH(x);
			vm->pc = pc + 6;
			break;
		case OP_STS:
			POP(x);
			TRY(store_scalar(vm, CL_ADDR(CL_R_SESSION, OP32(2)), OP8(1), x));
			vm->pc = pc + 6;
			break;
		case OP_LDC:
			TRY(load_scalar(vm, CL_ADDR(CL_R_CONST, OP32(2)), OP8(1), &x));
			PUSH(x);
			vm->pc = pc + 6;
			break;
		case OP_LDP:
			TRY(load_scalar(vm, CL_ADDR(CL_R_PERSISTENT, OP32(2)), OP8(1), &x));
			PUSH(x);
			vm->pc = pc + 6;
			break;
		case OP_STP:
			POP(x);
			TRY(store_scalar(vm, CL_ADDR(CL_R_PERSISTENT, OP32(2)), OP8(1), x));
			vm->pc = pc + 6;
			break;
		/* 2.3 addresses */
		case OP_ADDR: {
			uint32_t r = OP8(1), off = OP32(2);
			PUSH(CL_ADDR(r, r == CL_R_STACK ? vm->fp + off : off));
			vm->pc = pc + 6;
			break;
		}
		case OP_ADDRH: { /* ADDRH */
			uint32_t r = OP8(1), off = OP16(2);
			PUSH(CL_ADDR(r, r == CL_R_STACK ? vm->fp + off : off));
			vm->pc = pc + 4;
			break;
		}
		case OP_ADDRF:
			PUSH(CL_ADDR(CL_R_STACK, vm->fp + OP8(1)));
			vm->pc = pc + 2;
			break; /* ADDRF */
		case OP_INDEX:
			POP(x);
			POP(a);
			if (x >= OP32(3)) {
				trap = CL_TRAP_BOUNDS;
				goto trapped;
			}
			PUSH(a + x * OP16(1));
			vm->pc = pc + 7;
			break; /* INDEX */
		case OP_INDEXV:
			POP(x);
			POP(b);
			POP(a);
			if (x >= b) {
				trap = CL_TRAP_BOUNDS;
				goto trapped;
			}
			PUSH(a + x * OP16(1));
			vm->pc = pc + 3;
			break; /* INDEXV */
		case OP_FIELD:
			POP(a);
			PUSH(a + OP16(1));
			vm->pc = pc + 3;
			break; /* FIELD */
		/* 2.4 indirect */
		case OP_LDI:
			POP(a);
			TRY(load_scalar(vm, a, OP8(1), &x));
			PUSH(x);
			vm->pc = pc + 2;
			break;
		case OP_STI:
			POP(x);
			POP(a);
			TRY(store_scalar(vm, a, OP8(1), x));
			vm->pc = pc + 2;
			break;
		/* 2.5 views */
		case OP_VIEW:
			PUSH(OP32(1));
			vm->pc = pc + 5;
			break; /* VIEW */
		case OP_SLICE:
		case OP_SLICEF:
		case OP_SLICEFK: { /* SLICE, SLICEF, SLICEFK */
			uint32_t size = OP16(1), s, en, n, base;
			if (op == OP_SLICE) {
				POP(en);
				POP(s);
				POP(n);
				POP(base);
				vm->pc = pc + 3;
			} else {
				TRY(load_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(3)), CL_T_U32, &base));
				TRY(load_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(3) + 4), CL_T_U32, &n));
				if (op == OP_SLICEFK) {
					s = OP8(4);
				} else {
					TRY(load_scalar(vm, CL_ADDR(CL_R_STACK, vm->fp + OP8(4)), CL_T_U32, &s));
				}
				en = n;
				vm->pc = pc + 5;
			}
			if (s > en || en > n) {
				trap = CL_TRAP_BOUNDS;
				goto trapped;
			}
			PUSH(base + s * size);
			PUSH(en - s);
			break;
		}
		/* 2.6 blocks */
		case OP_COPY:
			POP(b);
			POP(a);
			TRY(cl_charge(vm, cl_blocks(OP32(1))));
			TRY(copy_bytes(vm, a, b, OP32(1)));
			vm->pc = pc + 5;
			break;
		case OP_COPYV: { /* COPYV */
			POP(d);
			POP(c);
			POP(b);
			POP(a); /* a n=b s=c m=d */
			if (b != d) {
				trap = CL_TRAP_BOUNDS;
				goto trapped;
			}
			uint64_t sz = (uint64_t)b * OP16(1);
			if (sz > MAX_REGION_SIZE) {
				trap = CL_TRAP_VM;
				goto trapped;
			}
			TRY(cl_charge(vm, cl_blocks((uint32_t)sz)));
			if (CL_TAG(a) == CL_R_PERSISTENT && sz > cl_hal_atomic_capacity(vm->hal)) {
				trap = CL_TRAP_TXN_CAPACITY;
				goto trapped;
			}
			TRY(copy_bytes(vm, a, c, (uint32_t)sz));
			vm->pc = pc + 3;
			break;
		}
		case OP_FILL: { /* FILL */
			unsigned t = OP8(1);
			uint32_t count = OP32(2);
			uint8_t pat[4];
			POP(x);
			POP(a);
			put_le32(pat, x);
			TRY(cl_charge(vm, cl_blocks(TYPE_WIDTHS[t] * count)));
			TRY(write_pattern(vm, a, pat, TYPE_WIDTHS[t], count));
			vm->pc = pc + 6;
			break;
		}
		case OP_FILLB: { /* FILLB */
			uint32_t size = OP16(1), count = OP32(3);
			POP(b);
			POP(a);
			TRY(cl_charge(vm, cl_blocks(size * count)));
			for (uint32_t i = 0; i < count; i++) {
				TRY(copy_bytes(vm, a + i * size, b, size));
			}
			vm->pc = pc + 7;
			break;
		}
		case OP_ZERO:
		case OP_WIPE: { /* ZERO, WIPE */
			static const uint8_t zero[1] = {0};
			POP(a);
			TRY(cl_charge(vm, cl_blocks(OP32(1))));
			TRY(write_pattern(vm, a, zero, 1, OP32(1)));
			vm->pc = pc + 5;
			break;
		}
		case OP_WIPEV: { /* WIPEV */
			static const uint8_t zero[1] = {0};
			POP(b);
			POP(a);
			uint64_t sz = (uint64_t)b * OP16(1);
			if (sz > MAX_REGION_SIZE) {
				trap = CL_TRAP_VM;
				goto trapped;
			}
			TRY(cl_charge(vm, cl_blocks((uint32_t)sz)));
			if (CL_TAG(a) == CL_R_PERSISTENT && sz > cl_hal_atomic_capacity(vm->hal)) {
				trap = CL_TRAP_TXN_CAPACITY;
				goto trapped;
			}
			TRY(write_pattern(vm, a, zero, 1, (uint32_t)sz));
			vm->pc = pc + 3;
			break;
		}
		case OP_EQUAL: { /* EQUAL, constant time */
			uint32_t size = OP16(1);
			POP(d);
			POP(c);
			POP(b);
			POP(a); /* a n=b, c m=d */
			uint64_t n1 = (uint64_t)b * size, n2 = (uint64_t)d * size;
			if (n1 > MAX_REGION_SIZE || n2 > MAX_REGION_SIZE) {
				trap = CL_TRAP_VM;
				goto trapped;
			}
			TRY(cl_charge(vm, cl_blocks((uint32_t)n1) + cl_blocks((uint32_t)n2)));
			uint32_t common = (uint32_t)(n1 < n2 ? n1 : n2), diff = 0;
			uint8_t ba[32], bb[32];
			for (uint32_t done = 0; done < common;) {
				uint32_t k = common - done < 32u ? common - done : 32u;
				TRY(cl_read(vm, a + done, ba, k));
				TRY(cl_read(vm, c + done, bb, k));
				for (uint32_t i = 0; i < k; i++) {
					diff |= (uint32_t)(ba[i] ^ bb[i]); /* no early exit (PLT-31) */
				}
				done += k;
			}
			PUSH((uint32_t)(b == d && diff == 0));
			vm->pc = pc + 3;
			break;
		}
		case OP_COMPARE: { /* COMPARE */
			unsigned t = OP8(1);
			uint32_t w = TYPE_WIDTHS[t];
			POP(d);
			POP(c);
			POP(b);
			POP(a);
			TRY(cl_charge(vm, cl_blocks(b * w) + cl_blocks(d * w)));
			int r = 0;
			uint32_t n = b < d ? b : d;
			for (uint32_t i = 0; i < n && r == 0; i++) {
				uint32_t xa, xb;
				TRY(load_scalar(vm, a + i * w, t, &xa));
				TRY(load_scalar(vm, c + i * w, t, &xb));
				int64_t va = value_of(xa, t), vb = value_of(xb, t);
				r = va < vb ? -1 : va > vb ? 1 : 0;
			}
			if (r == 0) {
				r = b < d ? -1 : b > d ? 1 : 0;
			}
			PUSH(normalize(r, CL_T_I8));
			vm->pc = pc + 2;
			break;
		}
		case OP_ENCODE: { /* ENCODE */
			unsigned t = OP8(1);
			bool be = OP8(2) == 0;
			uint32_t w = TYPE_WIDTHS[t];
			uint8_t buf[4];
			POP(x);
			POP(a);
			for (uint32_t i = 0; i < w; i++) {
				buf[be ? w - 1 - i : i] = (uint8_t)(x >> (8 * i));
			}
			TRY(cl_write(vm, a, buf, w));
			vm->pc = pc + 3;
			break;
		}
		case OP_DECODE: { /* DECODE */
			unsigned t = OP8(1);
			bool be = OP8(2) == 0;
			uint32_t w = TYPE_WIDTHS[t];
			uint8_t buf[4];
			POP(b);
			POP(a);
			if (b != w) {
				trap = CL_TRAP_BOUNDS;
				goto trapped;
			}
			TRY(cl_read(vm, a, buf, w));
			uint32_t raw = 0;
			for (uint32_t i = 0; i < w; i++) {
				raw |= (uint32_t)buf[be ? w - 1 - i : i] << (8 * i);
			}
			PUSH(normalize((int64_t)raw, t));
			vm->pc = pc + 3;
			break;
		}
		/* 2.7 arithmetic */
		case OP_ADD:
		case OP_SUB:
		case OP_MUL:
		case OP_DIV:
		case OP_REM:
		case OP_CADD:
		case OP_CSUB:
		case OP_CMUL:
		case OP_CDIV:
		case OP_CREM: {
			unsigned t = OP8(1);
			bool checked = op >= OP_CADD;
			unsigned kind = (unsigned)(checked ? op - OP_CADD : op - OP_ADD);
			POP(b);
			POP(a);
			int64_t xv = value_of(a, t), yv = value_of(b, t), r = 0;
			int err = 0;
			if (kind >= 3 && yv == 0) {
				err = CL_TRAP_DIV_ZERO;
			} else {
				if (kind == 0) {
					r = xv + yv;
				} else if (kind == 1) {
					r = xv - yv;
				} else if (kind == 2) {
					if (is_signed_type(t)) {
						r = xv * yv;
					} else {
						uint64_t u = (uint64_t)xv * (uint64_t)yv;
						r = u > 0xFFFFFFFFull ? (int64_t)0x100000000ll : (int64_t)u;
					}
				} else if (kind == 3) {
					r = xv / yv; /* C truncates toward zero (EXP-24) */
				} else {
					r = xv % yv; /* the sign of the dividend */
				}
				if (!fits_type(r, t)) {
					err = r > 0 ? CL_TRAP_OVERFLOW : CL_TRAP_UNDERFLOW;
				}
			}
			if (checked) {
				static const uint16_t codes[] = {0, CL_ERR_OVERFLOW, CL_ERR_UNDERFLOW,
								 CL_ERR_DIVISION_BY_ZERO};
				if (err) {
					vm->out_cat = CATEGORY_PLATFORM;
					vm->out_code = codes[err];
					PUSH(0);
				} else {
					vm->out_cat = 0;
					vm->out_code = 0;
					PUSH(normalize(r, t));
				}
			} else {
				if (err) {
					trap = err;
					goto trapped;
				}
				PUSH(normalize(r, t));
			}
			vm->pc = pc + 2;
			break;
		}
		case OP_NEG:
		case OP_CNEG: { /* NEG, CNEG */
			unsigned t = OP8(1);
			POP(a);
			int64_t r = -value_of(a, t);
			if (!fits_type(r, t)) {
				if (op == OP_NEG) {
					trap = CL_TRAP_NEGATION;
					goto trapped;
				}
				vm->out_cat = CATEGORY_PLATFORM;
				vm->out_code = CL_ERR_OVERFLOW;
				PUSH(0);
			} else {
				if (op == OP_CNEG) {
					vm->out_cat = 0;
					vm->out_code = 0;
				}
				PUSH(normalize(r, t));
			}
			vm->pc = pc + 2;
			break;
		}
		case OP_WADD:
		case OP_WSUB:
		case OP_WMUL: { /* WADD, WSUB, WMUL */
			unsigned t = OP8(1);
			POP(b);
			POP(a);
			uint32_t r = op == OP_WADD   ? a + b
				     : op == OP_WSUB ? a - b
						     : a * b; /* modulo 2^32, then normalized */
			PUSH(normalize((int64_t)r, t));
			vm->pc = pc + 2;
			break;
		}
		case OP_AND:
			POP(b);
			POP(a);
			PUSH(a & b);
			vm->pc = pc + 1;
			break;
		case OP_OR:
			POP(b);
			POP(a);
			PUSH(a | b);
			vm->pc = pc + 1;
			break;
		case OP_XOR:
			POP(b);
			POP(a);
			PUSH(a ^ b);
			vm->pc = pc + 1;
			break;
		case OP_INV:
			POP(a);
			PUSH(normalize((int64_t)(uint32_t)~a, OP8(1)));
			vm->pc = pc + 2;
			break;
		case OP_SHL:
		case OP_SHR: { /* SHL, SHR */
			unsigned t = OP8(1);
			POP(b);
			POP(a);
			if (b >= 8u * TYPE_WIDTHS[t]) {
				trap = CL_TRAP_SHIFT;
				goto trapped;
			}
			PUSH(normalize(op == OP_SHL ? (int64_t)((uint64_t)a << b) : (int64_t)(a >> b), t));
			vm->pc = pc + 2;
			break;
		}
		case OP_EQ:
			POP(b);
			POP(a);
			PUSH((uint32_t)(a == b));
			vm->pc = pc + 1;
			break;
		case OP_NE:
			POP(b);
			POP(a);
			PUSH((uint32_t)(a != b));
			vm->pc = pc + 1;
			break;
		case OP_LT:
		case OP_LE:
		case OP_GT:
		case OP_GE: {
			unsigned t = OP8(1);
			POP(b);
			POP(a);
			int64_t xv = value_of(a, t), yv = value_of(b, t);
			bool r = op == OP_LT ? xv < yv : op == OP_LE ? xv <= yv : op == OP_GT ? xv > yv : xv >= yv;
			PUSH((uint32_t)r);
			vm->pc = pc + 2;
			break;
		}
		case OP_BNOT:
			POP(a);
			PUSH(a ^ 1u);
			vm->pc = pc + 1;
			break;      /* BNOT */
		case OP_CCONVERT: { /* CCONVERT */
			unsigned s = OP8(1), t = OP8(2);
			POP(a);
			int64_t v = value_of(a, s);
			if (fits_type(v, t)) {
				vm->out_cat = 0;
				vm->out_code = 0;
				PUSH(normalize(v, t));
			} else {
				vm->out_cat = CATEGORY_PLATFORM;
				vm->out_code = CL_ERR_CONVERSION_RANGE;
				PUSH(0);
			}
			vm->pc = pc + 3;
			break;
		}
		case OP_TRUNC:
			POP(a);
			PUSH(normalize((int64_t)a, OP8(1)));
			vm->pc = pc + 2;
			break; /* TRUNC */
		/* 2.8 control (and the 8-bit jumps of 2.12) */
		case OP_JMP:
			vm->pc = (uint32_t)((int64_t)pc + 3 + (int16_t)OP16(1));
			break;
		case OP_JZ:
		case OP_JNZ:
			POP(a);
			vm->pc = ((a == 0) == (op == OP_JZ)) ? (uint32_t)((int64_t)pc + 3 + (int16_t)OP16(1)) : pc + 3;
			break;
		case OP_JMP8:
			vm->pc = (uint32_t)((int64_t)pc + 2 + (int8_t)OP8(1));
			break;
		case OP_JEQI8:
		case OP_JNEI8:
			POP(a); /* JEQI8, JNEI8 */
			vm->pc = ((a == OP8(1)) == (op == OP_JEQI8)) ? (uint32_t)((int64_t)pc + 3 + (int8_t)OP8(2))
								     : pc + 3;
			break;
		case OP_JLTI8:
		case OP_JLEI8:
		case OP_JGTI8:
		case OP_JGEI8: { /* JLTI8 ... JGEI8 */
			unsigned t = OP8(1);
			POP(a);
			int64_t xv = value_of(a, t), kv = value_of(OP8(2), t);
			bool r = op == OP_JLTI8   ? xv < kv
				 : op == OP_JLEI8 ? xv <= kv
				 : op == OP_JGTI8 ? xv > kv
						  : xv >= kv;
			vm->pc = r ? (uint32_t)((int64_t)pc + 4 + (int8_t)OP8(3)) : pc + 4;
			break;
		}
		case OP_JZ8:
		case OP_JNZ8:
			POP(a);
			vm->pc = ((a == 0) == (op == OP_JZ8)) ? (uint32_t)((int64_t)pc + 2 + (int8_t)OP8(1)) : pc + 2;
			break;
		case OP_SWITCH: { /* SWITCH */
			uint32_t n = OP16(1), end = pc + 3 + 2 * n;
			POP(a);
			if (a >= n) {
				trap = CL_TRAP_VM;
				goto trapped;
			}
			vm->pc = (uint32_t)((int64_t)end + (int16_t)get_le16(code + pc + 3 + 2 * a));
			break;
		}
		/* 2.9 calls and outcomes */
		case OP_CALL: { /* CALL */
			function_entry g = read_function(vm, OP16(1));
			uint32_t args = 4u * g.argument_count;
			if (vm->sp < args) {
				trap = CL_TRAP_VM;
				goto trapped;
			}
			uint32_t nfp = vm->sp - args;
			if (nfp > vm->stack_size || g.frame_size > vm->stack_size - nfp || 8u + args > g.frame_size) {
				trap = CL_TRAP_VM;
				goto trapped;
			}
			memmove(vm->stack + nfp + 8, vm->stack + nfp, args); /* the arguments become parameters */
			put_le32(vm->stack + nfp, pc + 3);
			put_le32(vm->stack + nfp + 4, vm->fp);
			memset(vm->stack + nfp + 8 + args, 0, g.frame_size - 8 - args); /* defaults (BC-25) */
			vm->fp = nfp;
			vm->sp = nfp + g.operand_base;
			vm->pc = g.code_offset;
			break;
		}
		case OP_RET:
		case OP_RETV:
		case OP_ERR:
		case OP_FWD:
		case OP_ERRRAISE: { /* RET RETV ERR FWD ERRRAISE */
			uint8_t cat = 0;
			uint16_t ecode = 0;
			bool has = false;
			uint32_t value = 0, cell = 0;
			if (op == OP_RETV) {
				POP(value);
				has = true;
			} else if (op == OP_ERR) {
				cat = OP8(1);
				ecode = OP16(2);
			} else if (op == OP_FWD) {
				cat = vm->out_cat;
				ecode = vm->out_code;
			} else if (op == OP_ERRRAISE) {
				POP(cell);
				cat = (uint8_t)(cell >> 16);
				ecode = (uint16_t)cell;
			}
			bool ended = false;
			TRY(leave(vm, cat, ecode, has, value, &ended, &out));
			if (ended) {
				return out;
			}
			break;
		}
		case OP_JERR:
			vm->pc = vm->out_cat ? (uint32_t)((int64_t)pc + 3 + (int16_t)OP16(1)) : pc + 3;
			break;
		case OP_JERR8:
			vm->pc = vm->out_cat ? (uint32_t)((int64_t)pc + 2 + (int8_t)OP8(1)) : pc + 2;
			break;
		case OP_JERRIS:
			vm->pc = (vm->out_cat == OP8(1) && vm->out_code == OP16(2))
					 ? (uint32_t)((int64_t)pc + 6 + (int16_t)OP16(4))
					 : pc + 6;
			break;
		case OP_JERRCAT:
			vm->pc = vm->out_cat == OP8(1) ? (uint32_t)((int64_t)pc + 4 + (int16_t)OP16(2)) : pc + 4;
			break;
		case OP_ERRCODE:
			PUSH(vm->out_code);
			vm->pc = pc + 1;
			break; /* ERRCODE */
		case OP_ERRGET:
			PUSH(((uint32_t)vm->out_cat << 16) | vm->out_code);
			vm->pc = pc + 1;
			break; /* ERRGET */
		/* 2.10 transactions */
		case OP_TXN_BEGIN:
			TRY(cl_hal_trap(cl_hal_txn_begin(vm->hal)));
			vm->txn = 1;
			vm->pc = pc + 1;
			break;
		case OP_TXN_COMMIT:
			TRY(cl_hal_trap(cl_hal_txn_commit(vm->hal)));
			vm->txn = 0;
			vm->pc = pc + 1;
			break;
		case OP_TXN_ABORT:
			TRY(cl_hal_trap(cl_hal_txn_abort(vm->hal)));
			vm->txn = 0;
			vm->pc = pc + 1;
			break;
		/* 2.11 natives */
		case OP_NATIVE:
			vm->pc = pc + 3;
			TRY(cl_native_call(vm, OP16(1)));
			break;
		default:
			trap = CL_TRAP_VM;
			goto trapped;
		}
	}

trapped:
	/* Cleanup after a trap (VEX-40). */
	if (vm->atomic) {
		(void)cl_hal_update_abort(vm->hal);
		vm->atomic = 0;
	}
	if (vm->txn) {
		(void)cl_hal_txn_abort(vm->hal);
		vm->txn = 0;
	}
	memset(vm->stack, 0, vm->stack_size);
	memset(vm->bounce, 0, CL_BOUNCE);
	if (trap == CL_TRAP_POWER_LOSS) {
		vm->state = CL_STATE_NO_SESSION;
		memset(vm->session, 0, vm->session_size);
		out.kind = CL_RESULT_NONE;
		return out;
	}
	out.kind = CL_RESULT_TRAP;
	out.code = (uint16_t)trap;
	return out;
}

/* ------------------------------------------------------------------ entry points (VEX-45) */
static cl_result misuse(void)
{
	cl_result r = {0};
	r.kind = CL_RESULT_MISUSE;
	return r;
}
static cl_result ok_result(void)
{
	cl_result r = {0};
	r.kind = CL_RESULT_OK;
	return r;
}

static cl_result handler(cl_vm *vm, int which)
{
	if (vm->entry[which] == NO_ENTRY) {
		return ok_result();
	}
	return run(vm, vm->entry[which], NULL, 0);
}

cl_result cl_vm_install(cl_vm *vm)
{
	if (vm->state != CL_STATE_NOT_INSTALLED) {
		return misuse();
	}
	vm->state = CL_STATE_NO_SESSION;
	cl_result r = handler(vm, ENTRY_INSTALL);
	if (r.kind != CL_RESULT_OK) {
		vm->state = CL_STATE_NOT_INSTALLED; /* BP-55 */
	}
	return r;
}

cl_result cl_vm_resume(cl_vm *vm)
{
	if (vm->state != CL_STATE_NOT_INSTALLED) {
		return misuse();
	}
	vm->state = CL_STATE_NO_SESSION;
	return ok_result();
}

static void end_session(cl_vm *vm)
{
	memset(vm->session, 0, vm->session_size);
	(void)cl_hal_keys_drop(vm->hal, CL_STORAGE_VOLATILE);
	cl_natives_drop_session(vm);
}

cl_result cl_vm_session_start(cl_vm *vm)
{
	if (vm->state == CL_STATE_NOT_INSTALLED) {
		return misuse();
	}
	end_session(vm);
	vm->state = CL_STATE_IN_SESSION;
	cl_result r = handler(vm, ENTRY_SESSION_START);
	if (r.kind != CL_RESULT_OK) {
		vm->state = CL_STATE_UNAVAILABLE; /* BP-55 */
	}
	return r;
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
	if (vm->entry[ENTRY_SELECT] == NO_ENTRY) {
		return ok_result();
	}
	vm->response = resp;
	vm->response_cap = cap;
	uint32_t cells[2] = {CL_ADDR(CL_R_RESPONSE, 0), cap};
	cl_result r = run(vm, vm->entry[ENTRY_SELECT], cells, 2);
	vm->response = NULL;
	vm->response_cap = 0;
	return r;
}

cl_result cl_vm_command(cl_vm *vm, const uint8_t *req, uint32_t len, uint8_t *resp, uint32_t cap)
{
	if (vm->state == CL_STATE_NOT_INSTALLED || vm->state == CL_STATE_NO_SESSION) {
		return misuse();
	}
	if (vm->state == CL_STATE_UNAVAILABLE) {
		cl_result r = {0};
		r.kind = CL_RESULT_TRAP;
		return r;
	} /* BP-55 */
	vm->request = req;
	vm->request_len = len;
	vm->response = resp;
	vm->response_cap = cap;
	uint32_t cells[4] = {CL_ADDR(CL_R_REQUEST, 0), len, CL_ADDR(CL_R_RESPONSE, 0), cap};
	cl_result r = run(vm, vm->entry[ENTRY_COMMAND], cells, 4);
	cl_natives_end_command(vm); /* VEX-48, BP-14 */
	(void)cl_hal_keys_drop(vm->hal, CL_STORAGE_COMMAND);
	vm->request = NULL;
	vm->response = NULL;
	vm->request_len = vm->response_cap = 0;
	if (r.kind == CL_RESULT_OK && r.has_count && r.count > cap) { /* HEP-9 */
		r.kind = CL_RESULT_TRAP;
		r.code = CL_TRAP_RESPONSE_COUNT;
		r.has_count = false;
	}
	return r;
}
