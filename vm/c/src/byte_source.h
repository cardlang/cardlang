/*
 * byte_source.h - the bytes of a view, one at a time, wherever the view is: in memory, or in persistent storage, which
 * is read in chunks.
 *
 * Usage: open the source, read bytes, and close it with the result of the work. A read that fails gives a zero byte,
 * and closing turns it into a trap. So the code in between doesn't have to check every byte.
 */
#ifndef CL_BYTE_SOURCE_H
#define CL_BYTE_SOURCE_H

#include "vm_internal.h"

#define CL_SOURCE_CHUNK 32U

typedef struct {
	cl_vm *vm;
	uint32_t length;
	/* Where the view starts in memory, or NULL if it's in persistent storage. */
	const uint8_t *memory;
	uint32_t storage_offset;
	/* The trap of the last read that failed, or 0. */
	int trap;
	/* The chunk of persistent storage that was read last. */
	bool has_chunk;
	uint32_t chunk_start;
	uint8_t chunk[CL_SOURCE_CHUNK];
} cl_byte_source;

/** Opens the view of length bytes at address. Returns 0, or a trap if there is no such view. */
int cl_source_open(cl_byte_source *source, cl_vm *vm, uint32_t address, uint32_t length);

/** The byte at index, which must be less than the source's length. */
uint8_t cl_source_byte(cl_byte_source *source, uint32_t index);

/** Wipes what was read from storage. Returns the trap of a read that failed, if any, and result otherwise. */
int cl_source_close(cl_byte_source *source, int result);

#endif
