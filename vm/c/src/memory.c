/*
 * memory.c - the regions of the VM's memory, and the operand stack (memory.h).
 */
#include "memory.h"

#include <string.h>

#include "byte_order.h"
#include "cells.h"
#include "vm_internal.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

/* How many bytes of a pattern cl_write_pattern writes into PERSISTENT at a time. */
#define PATTERN_CHUNK_SIZE 64U

int cl_read_persistent(cl_vm *vm, uint32_t offset, uint8_t *destination, uint32_t length)
{
	for (uint32_t done = 0; done < length;) {
		uint32_t chunk_length = length - done < CL_BOUNCE ? length - done : CL_BOUNCE;
		TRY(cl_hal_trap(cl_hal_read(vm->hal, offset + done, vm->bounce, chunk_length)));
		memcpy(destination + done, vm->bounce, chunk_length);
		done += chunk_length;
	}
	memset(vm->bounce, 0, CL_BOUNCE);
	return 0;
}

uint8_t *cl_region(cl_vm *vm, uint32_t address, uint32_t length, bool writing)
{
	return cl_region_inline(vm, address, length, writing);
}

int cl_read(cl_vm *vm, uint32_t address, uint8_t *destination, uint32_t length)
{
	return cl_read_inline(vm, address, destination, length);
}

int cl_write(cl_vm *vm, uint32_t address, const uint8_t *source, uint32_t length)
{
	return cl_write_inline(vm, address, source, length);
}

int cl_update_persistent(cl_vm *vm, uint32_t offset, const uint8_t *source, uint32_t length, uint32_t chunk_size,
			 bool repeat)
{
	TRY(cl_hal_trap(cl_hal_update_begin(vm->hal, offset, length)));
	vm->atomic = 1;
	for (uint32_t done = 0; done < length;) {
		uint32_t chunk_length = length - done < chunk_size ? length - done : chunk_size;
		const uint8_t *chunk = repeat ? source : source + done;
		TRY(cl_hal_trap(cl_hal_update_write(vm->hal, offset + done, chunk, chunk_length)));
		done += chunk_length;
	}
	int trap = cl_hal_trap(cl_hal_update_end(vm->hal));
	vm->atomic = 0;
	return trap;
}

int cl_write_pattern(cl_vm *vm, uint32_t address, const uint8_t *pattern, uint32_t pattern_length, uint32_t count)
{
	uint64_t wide_total = (uint64_t)pattern_length * count;
	if (wide_total > CL_MAX_REGION_SIZE) {
		return CL_TRAP_VM;
	}
	uint32_t total = (uint32_t)wide_total;
	if (CL_TAG(address) == CL_R_PERSISTENT) {
		uint8_t chunk[PATTERN_CHUNK_SIZE];
		/* Whole patterns only, so that each chunk starts with the pattern's first byte. */
		uint32_t chunk_size = (uint32_t)(sizeof chunk / pattern_length) * pattern_length;
		for (uint32_t i = 0; i < chunk_size; i++) {
			chunk[i] = pattern[i % pattern_length];
		}
		return cl_update_persistent(vm, CL_OFF(address), chunk, total, chunk_size, true);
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

int cl_copy(cl_vm *vm, uint32_t destination, uint32_t source, uint32_t length)
{
	bool to_persistent = CL_TAG(destination) == CL_R_PERSISTENT;
	bool from_persistent = CL_TAG(source) == CL_R_PERSISTENT;
	if (to_persistent && from_persistent) {
		return cl_hal_trap(cl_hal_copy(vm->hal, CL_OFF(destination), CL_OFF(source), length));
	}
	if (to_persistent) {
		/* From RAM or CONST. */
		const uint8_t *bytes = cl_region(vm, source, length, false);
		return bytes != NULL ? cl_write(vm, destination, bytes, length) : CL_TRAP_VM;
	}
	uint8_t *bytes = cl_region(vm, destination, length, true);
	if (bytes == NULL) {
		return CL_TRAP_VM;
	}
	/* A memmove for RAM to RAM, and chunks from PERSISTENT. */
	return cl_read(vm, source, bytes, length);
}
