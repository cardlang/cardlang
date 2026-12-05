/*
 * memory.h - the regions of the VM's memory, and the operand stack (VEX-7, VEX-11, VEX-26 to VEX-28, VEX-34, BC-23).
 *
 * An address is a region's tag and an offset. RAM and CONST are reached directly. PERSISTENT is reached only through
 * the HAL: reads in chunks, through the bounce buffer, and every write as one atomic update.
 *
 * The interpreter's loads and stores, and its operand stack, are inline: in its loop, the compiler sees the region of
 * a frame's address, and goes straight to the stack. Everything else is in memory.c.
 *
 * Convention: a function that can fail returns 0, or a trap code (vm_internal.h).
 */
#ifndef CL_MEMORY_H
#define CL_MEMORY_H

#include <string.h>

#include "byte_order.h"
#include "cells.h"
#include "cl_vm.h"

/* Region tags (VEX-7) and addresses (VEX-11): the tag in the top 3 bits, then the offset. */
enum {
	CL_R_CONST = 0,
	CL_R_PERSISTENT = 1,
	CL_R_SESSION = 2,
	CL_R_STACK = 3,
	CL_R_REQUEST = 4,
	CL_R_RESPONSE = 5
};
#define CL_ADDR(tag, off) ((((uint32_t)(tag)) << 29) | ((uint32_t)(off) & 0x1FFFFFFFu))
#define CL_TAG(a)         ((a) >> 29)
#define CL_OFF(a)         ((a) & 0x1FFFFFFFu)

/* The longest a region can be: the offset bits of an address. */
#define CL_MAX_REGION_SIZE 0x1FFFFFFFU
#define CL_CELL_SIZE       4U

/** Reads length bytes of PERSISTENT at offset into destination, through the bounce buffer (VEX-34). */
int cl_read_persistent(cl_vm *vm, uint32_t offset, uint8_t *destination, uint32_t length);

/**
 * Writes length bytes of PERSISTENT at offset, as one atomic update, from source in chunks of up to chunk_size bytes.
 * With repeat, the same chunk again and again. A failure leaves the update open, for the VM's cleanup (VEX-40).
 */
int cl_update_persistent(cl_vm *vm, uint32_t offset, const uint8_t *source, uint32_t length, uint32_t chunk_size,
			 bool repeat);

/** Writes a pattern, count times (FILL, ZERO, WIPE). Into PERSISTENT, one atomic update. */
int cl_write_pattern(cl_vm *vm, uint32_t address, const uint8_t *pattern, uint32_t pattern_length, uint32_t count);

/** Copies length bytes, even if source and destination overlap (VEX-15). */
int cl_copy(cl_vm *vm, uint32_t destination, uint32_t source, uint32_t length);

/** A direct pointer to length bytes of a RAM or CONST region, or NULL for PERSISTENT or out of range. */
uint8_t *cl_region(cl_vm *vm, uint32_t address, uint32_t length, bool writing);

/** Reads length bytes into destination, which is in RAM. */
int cl_read(cl_vm *vm, uint32_t address, uint8_t *destination, uint32_t length);

/** Writes length bytes from source, which is in RAM. Into PERSISTENT, one atomic update (VEX-28). */
int cl_write(cl_vm *vm, uint32_t address, const uint8_t *source, uint32_t length);

/** cl_region, in line. */
static inline uint8_t *cl_region_inline(cl_vm *vm, uint32_t address, uint32_t length, bool writing)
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
		return (vm->response != NULL && offset <= vm->response_cap && length <= vm->response_cap - offset)
			       ? vm->response + offset
			       : NULL;
	default:
		return NULL;
	}
}

/** cl_read, in line. */
static inline int cl_read_inline(cl_vm *vm, uint32_t address, uint8_t *destination, uint32_t length)
{
	if (CL_TAG(address) == CL_R_PERSISTENT) {
		return cl_read_persistent(vm, CL_OFF(address), destination, length);
	}
	const uint8_t *bytes = cl_region_inline(vm, address, length, false);
	if (bytes == NULL) {
		return CL_TRAP_VM;
	}
	memmove(destination, bytes, length);
	return 0;
}

/** cl_write, in line. */
static inline int cl_write_inline(cl_vm *vm, uint32_t address, const uint8_t *source, uint32_t length)
{
	if (CL_TAG(address) == CL_R_PERSISTENT) {
		return cl_update_persistent(vm, CL_OFF(address), source, length, CL_BOUNCE, false);
	}
	uint8_t *bytes = cl_region_inline(vm, address, length, true);
	if (bytes == NULL) {
		return CL_TRAP_VM;
	}
	memmove(bytes, source, length);
	return 0;
}

/** Reads a value of type, as a normalized cell (BC-4). */
static inline int cl_load_scalar(cl_vm *vm, uint32_t address, unsigned type, uint32_t *cell)
{
	uint8_t bytes[CL_CELL_SIZE] = {0};
	int trap = cl_read_inline(vm, address, bytes, CL_TYPE_WIDTHS[type]);
	if (trap != 0) {
		return trap;
	}
	*cell = cl_normalize((int64_t)cl_get_le32(bytes), type);
	return 0;
}

/** Writes the low bytes of cell, as wide as type. */
static inline int cl_store_scalar(cl_vm *vm, uint32_t address, unsigned type, uint32_t cell)
{
	uint8_t bytes[CL_CELL_SIZE];
	cl_put_le32(bytes, cell);
	return cl_write_inline(vm, address, bytes, CL_TYPE_WIDTHS[type]);
}

/** Pushes a cell on the operand stack, or traps if the stack is full. */
static inline int cl_push(cl_vm *vm, uint32_t cell)
{
	if (vm->sp > vm->stack_size - CL_CELL_SIZE) {
		return CL_TRAP_VM;
	}
	cl_put_le32(vm->stack + vm->sp, cell);
	vm->sp += CL_CELL_SIZE;
	return 0;
}

/** Pops a cell from the operand stack, or traps if it's empty. */
static inline int cl_pop(cl_vm *vm, uint32_t *cell)
{
	if (vm->sp < CL_CELL_SIZE) {
		return CL_TRAP_VM;
	}
	vm->sp -= CL_CELL_SIZE;
	*cell = cl_get_le32(vm->stack + vm->sp);
	return 0;
}

#endif
