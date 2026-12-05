/*
 * image.h - the image that the VM runs, as the loader found it (vm/image-format.md): its function table and entries.
 */
#ifndef CL_IMAGE_H
#define CL_IMAGE_H

#include "cl_vm.h"

/* The function index of an entry that the program doesn't have (IMG-5). */
#define CL_NO_ENTRY 0xFFFFU

/* The entries, in the order of the header (IMG-5). */
enum {
	CL_ENTRY_COMMAND = 0,
	CL_ENTRY_INSTALL = 1,
	CL_ENTRY_SESSION_START = 2,
	CL_ENTRY_SELECT = 3,
	CL_ENTRY_COUNT = 4
};

/* A function's payload (IMG-6): only a scalar comes back as a cell. */
enum {
	CL_PAYLOAD_SCALAR = 1
};

/* An entry of the function table (IMG-6). */
typedef struct {
	uint32_t code_offset;
	uint32_t frame_size;
	uint8_t argument_count;
	uint8_t payload;
	uint16_t operand_base;
} cl_function;

/** The function at index, which the loader checked. */
cl_function cl_read_function(const cl_vm *vm, uint16_t index);

/** The index of the function whose code contains pc. */
uint16_t cl_function_at(const cl_vm *vm, uint32_t pc);

#endif
