/*
 * byte_source.c - see byte_source.h.
 */
#include "byte_source.h"

#include <string.h>

#include "native_result.h"

int cl_source_open(cl_byte_source *source, cl_vm *vm, uint32_t address, uint32_t length)
{
	memset(source, 0, sizeof *source);
	source->vm = vm;
	source->length = length;

	if (CL_TAG(address) == CL_R_PERSISTENT) {
		source->storage_offset = CL_OFF(address);
		return 0;
	}

	source->memory = cl_region(vm, address, length, false);
	return source->memory != NULL ? 0 : CL_TRAP_VM;
}

/* Reads the chunk that starts at chunk_start, or what there is of it before the end. */
static void read_chunk(cl_byte_source *source, uint32_t chunk_start)
{
	uint32_t length = source->length - chunk_start;

	if (length > CL_SOURCE_CHUNK) {
		length = CL_SOURCE_CHUNK;
	}

	int trap = cl_status_result(
		cl_hal_read(source->vm->hal, source->storage_offset + chunk_start, source->chunk, length));

	if (trap != 0) {
		source->trap = trap;
		return;
	}
	source->chunk_start = chunk_start;
	source->has_chunk = true;
}

uint8_t cl_source_byte(cl_byte_source *source, uint32_t index)
{
	if (source->memory != NULL) {
		return source->memory[index];
	}

	uint32_t chunk_start = index - index % CL_SOURCE_CHUNK;

	if (!source->has_chunk || source->chunk_start != chunk_start) {
		source->has_chunk = false;
		read_chunk(source, chunk_start);
	}
	return source->has_chunk ? source->chunk[index - chunk_start] : 0;
}

int cl_source_close(cl_byte_source *source, int result)
{
	memset(source->chunk, 0, sizeof source->chunk);
	return source->trap != 0 ? source->trap : result;
}
