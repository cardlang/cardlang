/*
 * interpreter.c - the interpreter (interpreter.h): a port of the Python VM's src/cardlang/pyvm/vm.py,
 * current_instruction for current_instruction (bytecode version 1, vm/bytecode.md), which tests/interpreter_check.py
 * compares with it.
 *
 * Each current_instruction has a function, or each family of them, with no recursion (VEX-19). A trap returns through
 * every function to the loop, and then to one cleanup, never through longjmp (VEX-39). Every multi-byte value is
 * decoded byte by byte (V-13).
 */
#include "interpreter.h"

#include <string.h>

#include "byte_order.h"
#include "cells.h"
#include "image.h"
#include "memory.h"
#include "vm_internal.h"

/* The return address of the entry function's frame: when that frame ends, the entry ends. */
#define NO_RETURN_ADDRESS 0xFFFFFFFFu
/* The category of an outcome that is a platform error (BC-2). */
#define CATEGORY_PLATFORM 2u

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

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

/*
 * The sizes of an current_instruction's parts (vm/bytecode.md section 1): an current_instruction is its opcode, then
 * its operands, each a byte, a 16-bit half or a 32-bit word. Operands are read instruction their offset from the
 * current_instruction's start, and the next current_instruction follows the last operand.
 */
enum {
	OPCODE = 1,
	BYTE = 1,
	HALF = 2,
	WORD = 4
};

/* A frame: the return address and the caller's frame pointer, then the parameters and the locals (BC-24). */
enum {
	FRAME_RETURN_ADDRESS = 0,
	FRAME_CALLER = 4,
	FRAME_HEADER = 8
};

/* The bytes that EQUAL compares instruction a time. */
#define EQUAL_CHUNK_SIZE 32U
/* The bits of an error value (ERRGET, ERRRAISE): the category above the code. */
#define CATEGORY_SHIFT   16U

/* The instruction being executed. */
typedef struct {
	cl_vm *vm;
	/* The code section, and where the current_instruction starts in it. */
	const uint8_t *code;
	uint32_t pc;
	uint8_t opcode;
	/* Whether the entry's frame ended, and then its result. */
	bool ended;
	cl_result result;
} current_instruction;

static uint8_t operand8(const current_instruction *instruction, uint32_t offset)
{
	return instruction->code[instruction->pc + offset];
}

static uint16_t operand16(const current_instruction *instruction, uint32_t offset)
{
	return cl_get_le16(instruction->code + instruction->pc + offset);
}

static uint32_t operand32(const current_instruction *instruction, uint32_t offset)
{
	return cl_get_le32(instruction->code + instruction->pc + offset);
}

/* Goes on to the current_instruction after this one, which is size bytes long. */
static void next(const current_instruction *instruction, uint32_t size)
{
	instruction->vm->pc = instruction->pc + size;
}

/* Jumps by offset from the end of this current_instruction, if taken; otherwise goes on to the next one. */
static void branch(const current_instruction *instruction, bool taken, uint32_t size, int32_t offset)
{
	instruction->vm->pc = taken ? (uint32_t)((int64_t)instruction->pc + size + offset) : instruction->pc + size;
}

/* The address of a frame's slot. */
static uint32_t in_frame(const cl_vm *vm, uint32_t offset)
{
	return CL_ADDR(CL_R_STACK, vm->fp + offset);
}

/* The outcome that JERR and the others look instruction, and FWD passes on (BC-2). */
static void set_outcome(cl_vm *vm, uint8_t category, uint16_t code)
{
	vm->out_cat = category;
	vm->out_code = code;
}

/* 2.1 constants and stack */

static int push_byte(current_instruction *instruction)
{
	TRY(cl_push(instruction->vm, operand8(instruction, OPCODE)));
	next(instruction, OPCODE + BYTE);
	return 0;
}

static int push_half(current_instruction *instruction)
{
	TRY(cl_push(instruction->vm, operand16(instruction, OPCODE)));
	next(instruction, OPCODE + HALF);
	return 0;
}

static int push_word(current_instruction *instruction)
{
	TRY(cl_push(instruction->vm, operand32(instruction, OPCODE)));
	next(instruction, OPCODE + WORD);
	return 0;
}

/* PUSH0 and PUSH1. */
static int push_value(current_instruction *instruction, uint32_t value)
{
	TRY(cl_push(instruction->vm, value));
	next(instruction, OPCODE);
	return 0;
}

static int duplicate(current_instruction *instruction)
{
	uint32_t top;
	TRY(cl_pop(instruction->vm, &top));
	TRY(cl_push(instruction->vm, top));
	TRY(cl_push(instruction->vm, top));
	next(instruction, OPCODE);
	return 0;
}

static int drop(current_instruction *instruction)
{
	uint32_t top;
	TRY(cl_pop(instruction->vm, &top));
	next(instruction, OPCODE);
	return 0;
}

static int swap(current_instruction *instruction)
{
	uint32_t second;
	uint32_t first;
	TRY(cl_pop(instruction->vm, &second));
	TRY(cl_pop(instruction->vm, &first));
	TRY(cl_push(instruction->vm, second));
	TRY(cl_push(instruction->vm, first));
	next(instruction, OPCODE);
	return 0;
}

static int over(current_instruction *instruction)
{
	uint32_t second;
	uint32_t first;
	TRY(cl_pop(instruction->vm, &second));
	TRY(cl_pop(instruction->vm, &first));
	TRY(cl_push(instruction->vm, first));
	TRY(cl_push(instruction->vm, second));
	TRY(cl_push(instruction->vm, first));
	next(instruction, OPCODE);
	return 0;
}

static int duplicate_two(current_instruction *instruction)
{
	uint32_t second;
	uint32_t first;
	TRY(cl_pop(instruction->vm, &second));
	TRY(cl_pop(instruction->vm, &first));
	TRY(cl_push(instruction->vm, first));
	TRY(cl_push(instruction->vm, second));
	TRY(cl_push(instruction->vm, first));
	TRY(cl_push(instruction->vm, second));
	next(instruction, OPCODE);
	return 0;
}

static int drop_two(current_instruction *instruction)
{
	uint32_t top;
	TRY(cl_pop(instruction->vm, &top));
	TRY(cl_pop(instruction->vm, &top));
	next(instruction, OPCODE);
	return 0;
}

/* 2.2 scalar memory, region known, and the short forms of frame access (2.12, 2.13) */

/* Pushes the value of type instruction address. */
static int load(current_instruction *instruction, uint32_t address, unsigned type, uint32_t size)
{
	uint32_t value;
	TRY(cl_load_scalar(instruction->vm, address, type, &value));
	TRY(cl_push(instruction->vm, value));
	next(instruction, size);
	return 0;
}

/* Pops a value of type into address. */
static int store(current_instruction *instruction, uint32_t address, unsigned type, uint32_t size)
{
	uint32_t value;
	TRY(cl_pop(instruction->vm, &value));
	TRY(cl_store_scalar(instruction->vm, address, type, value));
	next(instruction, size);
	return 0;
}

/* LDF, STF, LDF8 and STF8: a type, then the slot's offset in the frame. */
static uint32_t frame_slot(const current_instruction *instruction, bool short_form)
{
	uint32_t offset = short_form ? operand8(instruction, OPCODE + BYTE) : operand16(instruction, OPCODE + BYTE);
	return in_frame(instruction->vm, offset);
}

/* LDS, STS, LDC, LDP and STP: a type, then the offset in the region. */
static uint32_t global_slot(const current_instruction *instruction, uint32_t region)
{
	return CL_ADDR(region, operand32(instruction, OPCODE + BYTE));
}

/* 2.3 addresses */

/* ADDR and ADDRH: the region, then the offset, which is from the frame for STACK. */
static int address_of(current_instruction *instruction, uint32_t offset, uint32_t size)
{
	uint32_t region = operand8(instruction, OPCODE);
	TRY(cl_push(instruction->vm, CL_ADDR(region, region == CL_R_STACK ? instruction->vm->fp + offset : offset)));
	next(instruction, size);
	return 0;
}

static int address_in_frame(current_instruction *instruction)
{
	TRY(cl_push(instruction->vm, in_frame(instruction->vm, operand8(instruction, OPCODE))));
	next(instruction, OPCODE + BYTE);
	return 0;
}

/* INDEX: an element's size, then the array's length, which is static. */
static int index_array(current_instruction *instruction)
{
	uint32_t index;
	uint32_t base;
	TRY(cl_pop(instruction->vm, &index));
	TRY(cl_pop(instruction->vm, &base));
	if (index >= operand32(instruction, OPCODE + HALF)) {
		return CL_TRAP_BOUNDS;
	}
	TRY(cl_push(instruction->vm, base + index * operand16(instruction, OPCODE)));
	next(instruction, OPCODE + HALF + WORD);
	return 0;
}

/* INDEXV: an element's size; the view's length is on the stack. */
static int index_view(current_instruction *instruction)
{
	uint32_t index;
	uint32_t length;
	uint32_t base;
	TRY(cl_pop(instruction->vm, &index));
	TRY(cl_pop(instruction->vm, &length));
	TRY(cl_pop(instruction->vm, &base));
	if (index >= length) {
		return CL_TRAP_BOUNDS;
	}
	TRY(cl_push(instruction->vm, base + index * operand16(instruction, OPCODE)));
	next(instruction, OPCODE + HALF);
	return 0;
}

static int field(current_instruction *instruction)
{
	uint32_t base;
	TRY(cl_pop(instruction->vm, &base));
	TRY(cl_push(instruction->vm, base + operand16(instruction, OPCODE)));
	next(instruction, OPCODE + HALF);
	return 0;
}

/* 2.4 indirect */

static int load_indirect(current_instruction *instruction)
{
	uint32_t address;
	TRY(cl_pop(instruction->vm, &address));
	return load(instruction, address, operand8(instruction, OPCODE), OPCODE + BYTE);
}

static int store_indirect(current_instruction *instruction)
{
	uint32_t value;
	uint32_t address;
	TRY(cl_pop(instruction->vm, &value));
	TRY(cl_pop(instruction->vm, &address));
	TRY(cl_store_scalar(instruction->vm, address, operand8(instruction, OPCODE), value));
	next(instruction, OPCODE + BYTE);
	return 0;
}

/* 2.5 views */

static int view(current_instruction *instruction)
{
	TRY(cl_push(instruction->vm, operand32(instruction, OPCODE)));
	next(instruction, OPCODE + WORD);
	return 0;
}

/*
 * SLICE takes a view and its start and end from the stack. SLICEF takes a view from the frame, to its end, from the
 * start in a frame slot; SLICEFK from a constant start.
 */
static int slice(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	uint32_t size = operand16(instruction, OPCODE);
	uint32_t start;
	uint32_t end;
	uint32_t length;
	uint32_t base;
	if (instruction->opcode == OP_SLICE) {
		TRY(cl_pop(vm, &end));
		TRY(cl_pop(vm, &start));
		TRY(cl_pop(vm, &length));
		TRY(cl_pop(vm, &base));
		next(instruction, OPCODE + HALF);
	} else {
		uint32_t slot = operand8(instruction, OPCODE + HALF);
		TRY(cl_load_scalar(vm, in_frame(vm, slot), CL_T_U32, &base));
		TRY(cl_load_scalar(vm, in_frame(vm, slot + CL_CELL_SIZE), CL_T_U32, &length));
		if (instruction->opcode == OP_SLICEFK) {
			start = operand8(instruction, OPCODE + HALF + BYTE);
		} else {
			TRY(cl_load_scalar(vm, in_frame(vm, operand8(instruction, OPCODE + HALF + BYTE)), CL_T_U32,
					   &start));
		}
		end = length;
		next(instruction, OPCODE + HALF + BYTE + BYTE);
	}
	if (start > end || end > length) {
		return CL_TRAP_BOUNDS;
	}
	TRY(cl_push(vm, base + start * size));
	TRY(cl_push(vm, end - start));
	return 0;
}

/* 2.6 blocks */

static int copy(current_instruction *instruction)
{
	uint32_t source;
	uint32_t destination;
	uint32_t length = operand32(instruction, OPCODE);
	TRY(cl_pop(instruction->vm, &source));
	TRY(cl_pop(instruction->vm, &destination));
	TRY(cl_charge(instruction->vm, cl_blocks(length)));
	TRY(cl_copy(instruction->vm, destination, source, length));
	next(instruction, OPCODE + WORD);
	return 0;
}

/* The bytes of count elements of size, which a view may hold: instruction most a region's size (VEX-11). */
static int view_bytes(uint32_t count, uint32_t size, uint32_t *bytes)
{
	uint64_t wide = (uint64_t)count * size;
	if (wide > CL_MAX_REGION_SIZE) {
		return CL_TRAP_VM;
	}
	*bytes = (uint32_t)wide;
	return 0;
}

/* A write of bytes into PERSISTENT must fit in one atomic update (VEX-29). */
static int check_atomic(cl_vm *vm, uint32_t destination, uint32_t bytes)
{
	if (CL_TAG(destination) == CL_R_PERSISTENT && bytes > cl_hal_atomic_capacity(vm->hal)) {
		return CL_TRAP_TXN_CAPACITY;
	}
	return 0;
}

static int copy_view(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	uint32_t source_length;
	uint32_t source;
	uint32_t length;
	uint32_t destination;
	TRY(cl_pop(vm, &source_length));
	TRY(cl_pop(vm, &source));
	TRY(cl_pop(vm, &length));
	TRY(cl_pop(vm, &destination));
	if (length != source_length) {
		return CL_TRAP_BOUNDS;
	}
	uint32_t bytes;
	TRY(view_bytes(length, operand16(instruction, OPCODE), &bytes));
	TRY(cl_charge(vm, cl_blocks(bytes)));
	TRY(check_atomic(vm, destination, bytes));
	TRY(cl_copy(vm, destination, source, bytes));
	next(instruction, OPCODE + HALF);
	return 0;
}

static int fill(current_instruction *instruction)
{
	unsigned type = operand8(instruction, OPCODE);
	uint32_t count = operand32(instruction, OPCODE + BYTE);
	uint8_t pattern[CL_CELL_SIZE];
	uint32_t value;
	uint32_t destination;
	TRY(cl_pop(instruction->vm, &value));
	TRY(cl_pop(instruction->vm, &destination));
	cl_put_le32(pattern, value);
	TRY(cl_charge(instruction->vm, cl_blocks(CL_TYPE_WIDTHS[type] * count)));
	TRY(cl_write_pattern(instruction->vm, destination, pattern, CL_TYPE_WIDTHS[type], count));
	next(instruction, OPCODE + BYTE + WORD);
	return 0;
}

/* FILLB: an element's size, then the count; the element is in memory. */
static int fill_with_element(current_instruction *instruction)
{
	uint32_t size = operand16(instruction, OPCODE);
	uint32_t count = operand32(instruction, OPCODE + HALF);
	uint32_t element;
	uint32_t destination;
	TRY(cl_pop(instruction->vm, &element));
	TRY(cl_pop(instruction->vm, &destination));
	TRY(cl_charge(instruction->vm, cl_blocks(size * count)));
	for (uint32_t i = 0; i < count; i++) {
		TRY(cl_copy(instruction->vm, destination + i * size, element, size));
	}
	next(instruction, OPCODE + HALF + WORD);
	return 0;
}

static const uint8_t ZERO_BYTE[1] = {0};

/* ZERO and WIPE, which differ only in what the compiler uses them for. */
static int zero(current_instruction *instruction)
{
	uint32_t length = operand32(instruction, OPCODE);
	uint32_t destination;
	TRY(cl_pop(instruction->vm, &destination));
	TRY(cl_charge(instruction->vm, cl_blocks(length)));
	TRY(cl_write_pattern(instruction->vm, destination, ZERO_BYTE, 1, length));
	next(instruction, OPCODE + WORD);
	return 0;
}

static int wipe_view(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	uint32_t length;
	uint32_t destination;
	TRY(cl_pop(vm, &length));
	TRY(cl_pop(vm, &destination));
	uint32_t bytes;
	TRY(view_bytes(length, operand16(instruction, OPCODE), &bytes));
	TRY(cl_charge(vm, cl_blocks(bytes)));
	TRY(check_atomic(vm, destination, bytes));
	TRY(cl_write_pattern(vm, destination, ZERO_BYTE, 1, bytes));
	next(instruction, OPCODE + HALF);
	return 0;
}

/* Whether length bytes instruction two addresses differ, in constant time: no early exit (PLT-31). */
static int differ(cl_vm *vm, uint32_t first, uint32_t second, uint32_t length, uint32_t *difference)
{
	uint8_t first_chunk[EQUAL_CHUNK_SIZE];
	uint8_t second_chunk[EQUAL_CHUNK_SIZE];
	for (uint32_t done = 0; done < length;) {
		uint32_t chunk_length = length - done < EQUAL_CHUNK_SIZE ? length - done : EQUAL_CHUNK_SIZE;
		TRY(cl_read(vm, first + done, first_chunk, chunk_length));
		TRY(cl_read(vm, second + done, second_chunk, chunk_length));
		for (uint32_t i = 0; i < chunk_length; i++) {
			*difference |= (uint32_t)(first_chunk[i] ^ second_chunk[i]);
		}
		done += chunk_length;
	}
	return 0;
}

static int equal(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	uint32_t size = operand16(instruction, OPCODE);
	uint32_t second_length;
	uint32_t second;
	uint32_t first_length;
	uint32_t first;
	TRY(cl_pop(vm, &second_length));
	TRY(cl_pop(vm, &second));
	TRY(cl_pop(vm, &first_length));
	TRY(cl_pop(vm, &first));
	uint32_t first_bytes;
	uint32_t second_bytes;
	if (view_bytes(first_length, size, &first_bytes) != 0 || view_bytes(second_length, size, &second_bytes) != 0) {
		return CL_TRAP_VM;
	}
	TRY(cl_charge(vm, cl_blocks(first_bytes) + cl_blocks(second_bytes)));
	uint32_t difference = 0;
	TRY(differ(vm, first, second, first_bytes < second_bytes ? first_bytes : second_bytes, &difference));
	TRY(cl_push(vm, (uint32_t)(first_length == second_length && difference == 0)));
	next(instruction, OPCODE + HALF);
	return 0;
}

/* -1, 0 or 1, as first is less than, equal to or greater than second. */
static int order_of(int64_t first, int64_t second)
{
	if (first < second) {
		return -1;
	}
	return first > second ? 1 : 0;
}

/* The order of the first elements of two arrays of type that differ, or 0. */
static int compare_elements(cl_vm *vm, unsigned type, uint32_t first, uint32_t second, uint32_t count, int *order)
{
	uint32_t width = CL_TYPE_WIDTHS[type];
	for (uint32_t i = 0; i < count && *order == 0; i++) {
		uint32_t first_cell;
		uint32_t second_cell;
		TRY(cl_load_scalar(vm, first + i * width, type, &first_cell));
		TRY(cl_load_scalar(vm, second + i * width, type, &second_cell));
		*order = order_of(cl_value_of(first_cell, type), cl_value_of(second_cell, type));
	}
	return 0;
}

/* COMPARE: two views of a type, element by element, then by length. */
static int compare(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	unsigned type = operand8(instruction, OPCODE);
	uint32_t width = CL_TYPE_WIDTHS[type];
	uint32_t second_length;
	uint32_t second;
	uint32_t first_length;
	uint32_t first;
	TRY(cl_pop(vm, &second_length));
	TRY(cl_pop(vm, &second));
	TRY(cl_pop(vm, &first_length));
	TRY(cl_pop(vm, &first));
	TRY(cl_charge(vm, cl_blocks(first_length * width) + cl_blocks(second_length * width)));
	int order = 0;
	uint32_t common = first_length < second_length ? first_length : second_length;
	TRY(compare_elements(vm, type, first, second, common, &order));
	if (order == 0) {
		order = order_of(first_length, second_length);
	}
	TRY(cl_push(vm, cl_normalize(order, CL_T_I8)));
	next(instruction, OPCODE + BYTE);
	return 0;
}

/* ENCODE and DECODE: a type, then the byte order, 0 for big-endian. */
static bool is_big_endian(const current_instruction *instruction)
{
	return operand8(instruction, OPCODE + BYTE) == 0;
}

static int encode(current_instruction *instruction)
{
	unsigned type = operand8(instruction, OPCODE);
	bool big_endian = is_big_endian(instruction);
	uint32_t width = CL_TYPE_WIDTHS[type];
	uint8_t bytes[CL_CELL_SIZE];
	uint32_t value;
	uint32_t destination;
	TRY(cl_pop(instruction->vm, &value));
	TRY(cl_pop(instruction->vm, &destination));
	for (uint32_t i = 0; i < width; i++) {
		bytes[big_endian ? width - 1 - i : i] = (uint8_t)(value >> (CL_BITS_PER_BYTE * i));
	}
	TRY(cl_write(instruction->vm, destination, bytes, width));
	next(instruction, OPCODE + BYTE + BYTE);
	return 0;
}

static int decode(current_instruction *instruction)
{
	unsigned type = operand8(instruction, OPCODE);
	bool big_endian = is_big_endian(instruction);
	uint32_t width = CL_TYPE_WIDTHS[type];
	uint8_t bytes[CL_CELL_SIZE];
	uint32_t length;
	uint32_t source;
	TRY(cl_pop(instruction->vm, &length));
	TRY(cl_pop(instruction->vm, &source));
	if (length != width) {
		return CL_TRAP_BOUNDS;
	}
	TRY(cl_read(instruction->vm, source, bytes, width));
	uint32_t raw = 0;
	for (uint32_t i = 0; i < width; i++) {
		raw |= (uint32_t)bytes[big_endian ? width - 1 - i : i] << (CL_BITS_PER_BYTE * i);
	}
	TRY(cl_push(instruction->vm, cl_normalize((int64_t)raw, type)));
	next(instruction, OPCODE + BYTE + BYTE);
	return 0;
}

/* 2.7 arithmetic, logic, comparison, conversion */

/* What a checked operation sets as its outcome for each trap of its unchecked form (BC-2). */
static const uint16_t CHECKED_ERRORS[] = {
	[CL_TRAP_OVERFLOW] = CL_ERR_OVERFLOW,
	[CL_TRAP_UNDERFLOW] = CL_ERR_UNDERFLOW,
	[CL_TRAP_DIV_ZERO] = CL_ERR_DIVISION_BY_ZERO,
};

/* The kinds of ADD to REM, and of CADD to CREM, in the order of their opcodes. */
enum {
	KIND_ADD = 0,
	KIND_SUB = 1,
	KIND_MUL = 2,
	KIND_DIV = 3,
	KIND_REM = 4
};

/* The result of an arithmetic operation, or the trap of its unchecked form. */
static int calculate(unsigned kind, unsigned type, int64_t first, int64_t second, int64_t *result)
{
	if (kind >= KIND_DIV && second == 0) {
		return CL_TRAP_DIV_ZERO;
	}
	if (kind == KIND_ADD) {
		*result = first + second;
	} else if (kind == KIND_SUB) {
		*result = first - second;
	} else if (kind == KIND_MUL && cl_is_signed_type(type)) {
		*result = first * second;
	} else if (kind == KIND_MUL) {
		/* A product above 32 bits stands for itself: any such value overflows. */
		uint64_t product = (uint64_t)first * (uint64_t)second;
		*result = product > UINT32_MAX ? (int64_t)UINT32_MAX + 1 : (int64_t)product;
	} else if (kind == KIND_DIV) {
		/* C truncates toward zero (EXP-24). */
		*result = first / second;
	} else {
		/* The remainder has the sign of the dividend. */
		*result = first % second;
	}
	if (!cl_fits_type(*result, type)) {
		return *result > 0 ? CL_TRAP_OVERFLOW : CL_TRAP_UNDERFLOW;
	}
	return 0;
}

/* ADD to REM, which trap, and CADD to CREM, which set the outcome instead (BC-2). */
static int arithmetic(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	unsigned type = operand8(instruction, OPCODE);
	bool checked = instruction->opcode >= OP_CADD;
	unsigned kind = (unsigned)(checked ? instruction->opcode - OP_CADD : instruction->opcode - OP_ADD);
	uint32_t second;
	uint32_t first;
	TRY(cl_pop(vm, &second));
	TRY(cl_pop(vm, &first));
	int64_t result = 0;
	int trap = calculate(kind, type, cl_value_of(first, type), cl_value_of(second, type), &result);
	if (!checked) {
		TRY(trap);
		TRY(cl_push(vm, cl_normalize(result, type)));
	} else if (trap != 0) {
		set_outcome(vm, CATEGORY_PLATFORM, CHECKED_ERRORS[trap]);
		TRY(cl_push(vm, 0));
	} else {
		set_outcome(vm, 0, 0);
		TRY(cl_push(vm, cl_normalize(result, type)));
	}
	next(instruction, OPCODE + BYTE);
	return 0;
}

/* NEG, which traps, and CNEG, which sets the outcome instead. */
static int negate(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	unsigned type = operand8(instruction, OPCODE);
	uint32_t cell;
	TRY(cl_pop(vm, &cell));
	int64_t result = -cl_value_of(cell, type);
	if (!cl_fits_type(result, type)) {
		if (instruction->opcode == OP_NEG) {
			return CL_TRAP_NEGATION;
		}
		set_outcome(vm, CATEGORY_PLATFORM, CL_ERR_OVERFLOW);
		TRY(cl_push(vm, 0));
	} else {
		if (instruction->opcode == OP_CNEG) {
			set_outcome(vm, 0, 0);
		}
		TRY(cl_push(vm, cl_normalize(result, type)));
	}
	next(instruction, OPCODE + BYTE);
	return 0;
}

/* WADD, WSUB and WMUL: modulo 2 to the 32, then normalized. */
static int wrapping(current_instruction *instruction)
{
	unsigned type = operand8(instruction, OPCODE);
	uint32_t second;
	uint32_t first;
	TRY(cl_pop(instruction->vm, &second));
	TRY(cl_pop(instruction->vm, &first));
	uint32_t result;
	if (instruction->opcode == OP_WADD) {
		result = first + second;
	} else if (instruction->opcode == OP_WSUB) {
		result = first - second;
	} else {
		result = first * second;
	}
	TRY(cl_push(instruction->vm, cl_normalize((int64_t)result, type)));
	next(instruction, OPCODE + BYTE);
	return 0;
}

/* AND, OR, XOR, EQ and NE, on whole cells. */
static int bitwise(current_instruction *instruction)
{
	uint32_t second;
	uint32_t first;
	TRY(cl_pop(instruction->vm, &second));
	TRY(cl_pop(instruction->vm, &first));
	uint32_t result;
	if (instruction->opcode == OP_AND) {
		result = first & second;
	} else if (instruction->opcode == OP_OR) {
		result = first | second;
	} else if (instruction->opcode == OP_XOR) {
		result = first ^ second;
	} else if (instruction->opcode == OP_EQ) {
		result = (uint32_t)(first == second);
	} else {
		result = (uint32_t)(first != second);
	}
	TRY(cl_push(instruction->vm, result));
	next(instruction, OPCODE);
	return 0;
}

static int invert(current_instruction *instruction)
{
	uint32_t cell;
	TRY(cl_pop(instruction->vm, &cell));
	TRY(cl_push(instruction->vm, cl_normalize((int64_t)(uint32_t)~cell, operand8(instruction, OPCODE))));
	next(instruction, OPCODE + BYTE);
	return 0;
}

static int shift(current_instruction *instruction)
{
	unsigned type = operand8(instruction, OPCODE);
	uint32_t count;
	uint32_t cell;
	TRY(cl_pop(instruction->vm, &count));
	TRY(cl_pop(instruction->vm, &cell));
	if (count >= CL_BITS_PER_BYTE * CL_TYPE_WIDTHS[type]) {
		return CL_TRAP_SHIFT;
	}
	int64_t result = instruction->opcode == OP_SHL ? (int64_t)((uint64_t)cell << count) : (int64_t)(cell >> count);
	TRY(cl_push(instruction->vm, cl_normalize(result, type)));
	next(instruction, OPCODE + BYTE);
	return 0;
}

/* The orders of LT, LE, GT and GE, and of JLTI8 to JGEI8: the opcodes of each are in this order. */
enum {
	ORDER_LESS = 0,
	ORDER_LESS_OR_EQUAL = 1,
	ORDER_GREATER = 2
};

static bool in_order(unsigned order, int64_t first, int64_t second)
{
	if (order == ORDER_LESS) {
		return first < second;
	}
	if (order == ORDER_LESS_OR_EQUAL) {
		return first <= second;
	}
	if (order == ORDER_GREATER) {
		return first > second;
	}
	return first >= second;
}

static int compare_values(current_instruction *instruction)
{
	unsigned type = operand8(instruction, OPCODE);
	uint32_t second;
	uint32_t first;
	TRY(cl_pop(instruction->vm, &second));
	TRY(cl_pop(instruction->vm, &first));
	bool result = in_order(instruction->opcode - OP_LT, cl_value_of(first, type), cl_value_of(second, type));
	TRY(cl_push(instruction->vm, (uint32_t)result));
	next(instruction, OPCODE + BYTE);
	return 0;
}

static int boolean_not(current_instruction *instruction)
{
	uint32_t cell;
	TRY(cl_pop(instruction->vm, &cell));
	TRY(cl_push(instruction->vm, cell ^ 1U));
	next(instruction, OPCODE);
	return 0;
}

/* CCONVERT: the source's type, then the target's. Sets the outcome. */
static int convert(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	unsigned source = operand8(instruction, OPCODE);
	unsigned target = operand8(instruction, OPCODE + BYTE);
	uint32_t cell;
	TRY(cl_pop(vm, &cell));
	int64_t value = cl_value_of(cell, source);
	if (cl_fits_type(value, target)) {
		set_outcome(vm, 0, 0);
		TRY(cl_push(vm, cl_normalize(value, target)));
	} else {
		set_outcome(vm, CATEGORY_PLATFORM, CL_ERR_CONVERSION_RANGE);
		TRY(cl_push(vm, 0));
	}
	next(instruction, OPCODE + BYTE + BYTE);
	return 0;
}

static int truncate(current_instruction *instruction)
{
	uint32_t cell;
	TRY(cl_pop(instruction->vm, &cell));
	TRY(cl_push(instruction->vm, cl_normalize((int64_t)cell, operand8(instruction, OPCODE))));
	next(instruction, OPCODE + BYTE);
	return 0;
}

/* 2.8 control, and the short jumps of 2.12 and 2.13 */

static int jump(current_instruction *instruction)
{
	branch(instruction, true, OPCODE + HALF, (int16_t)operand16(instruction, OPCODE));
	return 0;
}

static int jump_short(current_instruction *instruction)
{
	branch(instruction, true, OPCODE + BYTE, (int8_t)operand8(instruction, OPCODE));
	return 0;
}

/* JZ and JNZ, or JZ8 and JNZ8 in the short form. */
static int jump_if_zero(current_instruction *instruction, unsigned if_zero, bool short_form)
{
	uint32_t cell;
	TRY(cl_pop(instruction->vm, &cell));
	bool taken = (cell == 0) == (instruction->opcode == if_zero);
	if (short_form) {
		branch(instruction, taken, OPCODE + BYTE, (int8_t)operand8(instruction, OPCODE));
	} else {
		branch(instruction, taken, OPCODE + HALF, (int16_t)operand16(instruction, OPCODE));
	}
	return 0;
}

/* JEQI8 and JNEI8: a constant byte, then the jump. */
static int jump_if_equal(current_instruction *instruction)
{
	uint32_t cell;
	TRY(cl_pop(instruction->vm, &cell));
	bool taken = (cell == operand8(instruction, OPCODE)) == (instruction->opcode == OP_JEQI8);
	branch(instruction, taken, OPCODE + BYTE + BYTE, (int8_t)operand8(instruction, OPCODE + BYTE));
	return 0;
}

/* JLTI8 to JGEI8: a type, a constant byte of that type, then the jump. */
static int jump_if_in_order(current_instruction *instruction)
{
	unsigned type = operand8(instruction, OPCODE);
	uint32_t cell;
	TRY(cl_pop(instruction->vm, &cell));
	int64_t constant = cl_value_of(operand8(instruction, OPCODE + BYTE), type);
	bool taken = in_order(instruction->opcode - OP_JLTI8, cl_value_of(cell, type), constant);
	branch(instruction, taken, OPCODE + BYTE + BYTE + BYTE, (int8_t)operand8(instruction, OPCODE + BYTE + BYTE));
	return 0;
}

/* SWITCH: the number of cases, then a jump for each, from the end of the current_instruction. */
static int switch_on(current_instruction *instruction)
{
	uint32_t cases = operand16(instruction, OPCODE);
	uint32_t end = instruction->pc + OPCODE + HALF + HALF * cases;
	uint32_t index;
	TRY(cl_pop(instruction->vm, &index));
	if (index >= cases) {
		return CL_TRAP_VM;
	}
	instruction->vm->pc = (uint32_t)((int64_t)end + (int16_t)operand16(instruction, OPCODE + HALF + HALF * index));
	return 0;
}

/* 2.9 calls and outcomes */

/* CALL: the arguments on the stack become the callee's parameters, in a new frame above them (BC-25). */
static int call(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	cl_function callee = cl_read_function(vm, operand16(instruction, OPCODE));
	uint32_t arguments = CL_CELL_SIZE * callee.argument_count;
	if (vm->sp < arguments) {
		return CL_TRAP_VM;
	}
	uint32_t frame = vm->sp - arguments;
	if (frame > vm->stack_size || callee.frame_size > vm->stack_size - frame ||
	    FRAME_HEADER + arguments > callee.frame_size) {
		return CL_TRAP_VM;
	}
	memmove(vm->stack + frame + FRAME_HEADER, vm->stack + frame, arguments);
	cl_put_le32(vm->stack + frame + FRAME_RETURN_ADDRESS, instruction->pc + OPCODE + HALF);
	cl_put_le32(vm->stack + frame + FRAME_CALLER, vm->fp);
	/* The locals start as zeros (BC-25). */
	memset(vm->stack + frame + FRAME_HEADER + arguments, 0, callee.frame_size - FRAME_HEADER - arguments);
	vm->fp = frame;
	vm->sp = frame + callee.operand_base;
	vm->pc = callee.code_offset;
	return 0;
}

/* Ends the current frame with an outcome (BC-26). When it's the entry's frame, the entry ends with it. */
static int leave(current_instruction *instruction, uint8_t category, uint16_t code, bool has_value, uint32_t value)
{
	cl_vm *vm = instruction->vm;
	cl_function function = cl_read_function(vm, cl_function_at(vm, vm->pc));
	if (vm->fp > vm->stack_size || function.frame_size > vm->stack_size - vm->fp) {
		return CL_TRAP_VM;
	}
	uint32_t return_address = cl_get_le32(vm->stack + vm->fp + FRAME_RETURN_ADDRESS);
	uint32_t caller = cl_get_le32(vm->stack + vm->fp + FRAME_CALLER);
	/* Nothing of the frame is left behind (BC-28, PLT-35). */
	memset(vm->stack + vm->fp, 0, function.frame_size);
	vm->sp = vm->fp;
	set_outcome(vm, category, code);
	if (return_address == NO_RETURN_ADDRESS) {
		instruction->ended = true;
		instruction->result.kind = category == 0 ? CL_RESULT_OK : CL_RESULT_ERR;
		instruction->result.category = category;
		instruction->result.code = code;
		instruction->result.has_count = category == 0 && has_value;
		instruction->result.count = value;
		return 0;
	}
	vm->fp = caller;
	vm->pc = return_address;
	if (function.payload == CL_PAYLOAD_SCALAR) {
		return cl_push(vm, category == 0 ? value : 0U);
	}
	return 0;
}

/* RET, RETV, ERR, FWD and ERRRAISE: the ways a function ends. */
static int return_from(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	uint8_t category = 0;
	uint16_t code = 0;
	bool has_value = false;
	uint32_t value = 0;
	if (instruction->opcode == OP_RETV) {
		TRY(cl_pop(vm, &value));
		has_value = true;
	} else if (instruction->opcode == OP_ERR) {
		category = operand8(instruction, OPCODE);
		code = operand16(instruction, OPCODE + BYTE);
	} else if (instruction->opcode == OP_FWD) {
		category = vm->out_cat;
		code = vm->out_code;
	} else if (instruction->opcode == OP_ERRRAISE) {
		uint32_t error;
		TRY(cl_pop(vm, &error));
		category = (uint8_t)(error >> CATEGORY_SHIFT);
		code = (uint16_t)error;
	}
	return leave(instruction, category, code, has_value, value);
}

/* JERR and JERR8: whether the last outcome is an error. */
static int jump_if_error(current_instruction *instruction, bool short_form)
{
	bool taken = instruction->vm->out_cat != 0;
	if (short_form) {
		branch(instruction, taken, OPCODE + BYTE, (int8_t)operand8(instruction, OPCODE));
	} else {
		branch(instruction, taken, OPCODE + HALF, (int16_t)operand16(instruction, OPCODE));
	}
	return 0;
}

/* JERRIS: a category and a code, then the jump. */
static int jump_if_error_is(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	bool taken =
		vm->out_cat == operand8(instruction, OPCODE) && vm->out_code == operand16(instruction, OPCODE + BYTE);
	branch(instruction, taken, OPCODE + BYTE + HALF + HALF, (int16_t)operand16(instruction, OPCODE + BYTE + HALF));
	return 0;
}

/* JERRCAT: a category, then the jump. */
static int jump_if_category(current_instruction *instruction)
{
	bool taken = instruction->vm->out_cat == operand8(instruction, OPCODE);
	branch(instruction, taken, OPCODE + BYTE + HALF, (int16_t)operand16(instruction, OPCODE + BYTE));
	return 0;
}

static int error_code(current_instruction *instruction)
{
	TRY(cl_push(instruction->vm, instruction->vm->out_code));
	next(instruction, OPCODE);
	return 0;
}

static int error_value(current_instruction *instruction)
{
	TRY(cl_push(instruction->vm,
		    ((uint32_t)instruction->vm->out_cat << CATEGORY_SHIFT) | instruction->vm->out_code));
	next(instruction, OPCODE);
	return 0;
}

/* 2.10 transactions */

static int transaction(current_instruction *instruction, cl_status status, uint8_t in_transaction)
{
	TRY(cl_hal_trap(status));
	instruction->vm->txn = in_transaction;
	next(instruction, OPCODE);
	return 0;
}

/* 2.11 natives */

static int native(current_instruction *instruction)
{
	instruction->vm->pc = instruction->pc + OPCODE + HALF;
	return cl_native_call(instruction->vm, operand16(instruction, OPCODE));
}

/* Executes the current_instruction instruction pc. Each case calls a function of its own, which the compiler puts in
 * line. */
/* NOLINTNEXTLINE(readability-function-size): one case for each opcode. */
static int execute(current_instruction *instruction)
{
	cl_vm *vm = instruction->vm;
	switch (instruction->opcode) {
	case OP_PUSH_B:
		return push_byte(instruction);
	case OP_PUSH_H:
		return push_half(instruction);
	case OP_PUSH_W:
		return push_word(instruction);
	case OP_PUSH0:
		return push_value(instruction, 0);
	case OP_PUSH1:
		return push_value(instruction, 1);
	case OP_DUP:
		return duplicate(instruction);
	case OP_DROP:
		return drop(instruction);
	case OP_SWAP:
		return swap(instruction);
	case OP_OVER:
		return over(instruction);
	case OP_DUP2:
		return duplicate_two(instruction);
	case OP_DROP2:
		return drop_two(instruction);
	case OP_LDF:
		return load(instruction, frame_slot(instruction, false), operand8(instruction, OPCODE),
			    OPCODE + BYTE + HALF);
	case OP_LDF8:
		return load(instruction, frame_slot(instruction, true), operand8(instruction, OPCODE),
			    OPCODE + BYTE + BYTE);
	case OP_LDFW:
		return load(instruction, in_frame(vm, operand8(instruction, OPCODE)), CL_T_U32, OPCODE + BYTE);
	case OP_LDFB:
		return load(instruction, in_frame(vm, operand8(instruction, OPCODE)), CL_T_U8, OPCODE + BYTE);
	case OP_STF:
		return store(instruction, frame_slot(instruction, false), operand8(instruction, OPCODE),
			     OPCODE + BYTE + HALF);
	case OP_STF8:
		return store(instruction, frame_slot(instruction, true), operand8(instruction, OPCODE),
			     OPCODE + BYTE + BYTE);
	case OP_STFW:
		return store(instruction, in_frame(vm, operand8(instruction, OPCODE)), CL_T_U32, OPCODE + BYTE);
	case OP_STFB:
		return store(instruction, in_frame(vm, operand8(instruction, OPCODE)), CL_T_U8, OPCODE + BYTE);
	case OP_LDS:
		return load(instruction, global_slot(instruction, CL_R_SESSION), operand8(instruction, OPCODE),
			    OPCODE + BYTE + WORD);
	case OP_STS:
		return store(instruction, global_slot(instruction, CL_R_SESSION), operand8(instruction, OPCODE),
			     OPCODE + BYTE + WORD);
	case OP_LDC:
		return load(instruction, global_slot(instruction, CL_R_CONST), operand8(instruction, OPCODE),
			    OPCODE + BYTE + WORD);
	case OP_LDP:
		return load(instruction, global_slot(instruction, CL_R_PERSISTENT), operand8(instruction, OPCODE),
			    OPCODE + BYTE + WORD);
	case OP_STP:
		return store(instruction, global_slot(instruction, CL_R_PERSISTENT), operand8(instruction, OPCODE),
			     OPCODE + BYTE + WORD);
	case OP_ADDR:
		return address_of(instruction, operand32(instruction, OPCODE + BYTE), OPCODE + BYTE + WORD);
	case OP_ADDRH:
		return address_of(instruction, operand16(instruction, OPCODE + BYTE), OPCODE + BYTE + HALF);
	case OP_ADDRF:
		return address_in_frame(instruction);
	case OP_INDEX:
		return index_array(instruction);
	case OP_INDEXV:
		return index_view(instruction);
	case OP_FIELD:
		return field(instruction);
	case OP_LDI:
		return load_indirect(instruction);
	case OP_STI:
		return store_indirect(instruction);
	case OP_VIEW:
		return view(instruction);
	case OP_SLICE:
	case OP_SLICEF:
	case OP_SLICEFK:
		return slice(instruction);
	case OP_COPY:
		return copy(instruction);
	case OP_COPYV:
		return copy_view(instruction);
	case OP_FILL:
		return fill(instruction);
	case OP_FILLB:
		return fill_with_element(instruction);
	case OP_ZERO:
	case OP_WIPE:
		return zero(instruction);
	case OP_WIPEV:
		return wipe_view(instruction);
	case OP_EQUAL:
		return equal(instruction);
	case OP_COMPARE:
		return compare(instruction);
	case OP_ENCODE:
		return encode(instruction);
	case OP_DECODE:
		return decode(instruction);
	case OP_ADD:
	case OP_SUB:
	case OP_MUL:
	case OP_DIV:
	case OP_REM:
	case OP_CADD:
	case OP_CSUB:
	case OP_CMUL:
	case OP_CDIV:
	case OP_CREM:
		return arithmetic(instruction);
	case OP_NEG:
	case OP_CNEG:
		return negate(instruction);
	case OP_WADD:
	case OP_WSUB:
	case OP_WMUL:
		return wrapping(instruction);
	case OP_AND:
	case OP_OR:
	case OP_XOR:
	case OP_EQ:
	case OP_NE:
		return bitwise(instruction);
	case OP_INV:
		return invert(instruction);
	case OP_SHL:
	case OP_SHR:
		return shift(instruction);
	case OP_LT:
	case OP_LE:
	case OP_GT:
	case OP_GE:
		return compare_values(instruction);
	case OP_BNOT:
		return boolean_not(instruction);
	case OP_CCONVERT:
		return convert(instruction);
	case OP_TRUNC:
		return truncate(instruction);
	case OP_JMP:
		return jump(instruction);
	case OP_JMP8:
		return jump_short(instruction);
	case OP_JZ:
	case OP_JNZ:
		return jump_if_zero(instruction, OP_JZ, false);
	case OP_JZ8:
	case OP_JNZ8:
		return jump_if_zero(instruction, OP_JZ8, true);
	case OP_JEQI8:
	case OP_JNEI8:
		return jump_if_equal(instruction);
	case OP_JLTI8:
	case OP_JLEI8:
	case OP_JGTI8:
	case OP_JGEI8:
		return jump_if_in_order(instruction);
	case OP_SWITCH:
		return switch_on(instruction);
	case OP_CALL:
		return call(instruction);
	case OP_RET:
	case OP_RETV:
	case OP_ERR:
	case OP_FWD:
	case OP_ERRRAISE:
		return return_from(instruction);
	case OP_JERR:
		return jump_if_error(instruction, false);
	case OP_JERR8:
		return jump_if_error(instruction, true);
	case OP_JERRIS:
		return jump_if_error_is(instruction);
	case OP_JERRCAT:
		return jump_if_category(instruction);
	case OP_ERRCODE:
		return error_code(instruction);
	case OP_ERRGET:
		return error_value(instruction);
	case OP_TXN_BEGIN:
		return transaction(instruction, cl_hal_txn_begin(vm->hal), 1);
	case OP_TXN_COMMIT:
		return transaction(instruction, cl_hal_txn_commit(vm->hal), 0);
	case OP_TXN_ABORT:
		return transaction(instruction, cl_hal_txn_abort(vm->hal), 0);
	case OP_NATIVE:
		return native(instruction);
	default:
		return CL_TRAP_VM;
	}
}

/* Sets up the entry's frame (BC-24): no return address, the argument cells, and zeros for the locals. */
static int enter(cl_vm *vm, uint16_t index, const uint32_t *cells, uint32_t cell_count)
{
	cl_function function = cl_read_function(vm, index);
	if (function.frame_size > vm->stack_size || FRAME_HEADER + CL_CELL_SIZE * cell_count > function.frame_size) {
		return CL_TRAP_VM;
	}
	vm->fp = 0;
	cl_put_le32(vm->stack + FRAME_RETURN_ADDRESS, NO_RETURN_ADDRESS);
	cl_put_le32(vm->stack + FRAME_CALLER, 0);
	for (uint32_t i = 0; i < cell_count; i++) {
		cl_put_le32(vm->stack + FRAME_HEADER + CL_CELL_SIZE * i, cells[i]);
	}
	uint32_t parameters = FRAME_HEADER + CL_CELL_SIZE * cell_count;
	memset(vm->stack + parameters, 0, function.frame_size - parameters);
	vm->sp = function.operand_base;
	vm->pc = function.code_offset;
	vm->budget = vm->budget_cfg;
	set_outcome(vm, 0, 0);
	return 0;
}

/* The loop: one current_instruction after another, each charged to the budget, until the entry's frame ends or a trap.
 */
static int run_entry(cl_vm *vm, cl_result *result)
{
	current_instruction instruction = {.vm = vm, .code = vm->image + vm->code_off};
	for (;;) {
		instruction.pc = vm->pc;
		if (instruction.pc >= vm->code_size) {
			return CL_TRAP_VM;
		}
		TRY(cl_charge(vm, 1));
		instruction.opcode = instruction.code[instruction.pc];
		TRY(execute(&instruction));
		if (instruction.ended) {
			*result = instruction.result;
			return 0;
		}
	}
}

/* The cleanup after a trap (VEX-40), and the trap as the entry's result. */
static cl_result after_trap(cl_vm *vm, int trap)
{
	cl_result result = {0};
	if (vm->atomic != 0) {
		/* The trap is the outcome, whatever the abort says. */
		(void)cl_hal_update_abort(vm->hal);
		vm->atomic = 0;
	}
	if (vm->txn != 0) {
		(void)cl_hal_txn_abort(vm->hal);
		vm->txn = 0;
	}
	memset(vm->stack, 0, vm->stack_size);
	memset(vm->bounce, 0, CL_BOUNCE);
	if (trap == CL_TRAP_POWER_LOSS) {
		/* No result: the session is lost with the RAM (VEX-43). */
		vm->state = CL_STATE_NO_SESSION;
		memset(vm->session, 0, vm->session_size);
		result.kind = CL_RESULT_NONE;
		return result;
	}
	result.kind = CL_RESULT_TRAP;
	result.code = (uint16_t)trap;
	return result;
}

cl_result cl_run(cl_vm *vm, uint16_t index, const uint32_t *cells, uint32_t cell_count)
{
	cl_result result = {0};
	int trap = enter(vm, index, cells, cell_count);
	if (trap == 0) {
		trap = run_entry(vm, &result);
	}
	return trap == 0 ? result : after_trap(vm, trap);
}
