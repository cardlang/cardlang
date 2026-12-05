/*
 * native_views.h - the views that natives hand to the HAL, as descriptors (HAL-11, HAL-12), and the one output that
 * the native library writes itself.
 *
 * A view in RAM or CONST is a pointer. A view in persistent storage is read through a reader, and written through a
 * writer that opens an atomic update.
 */
#ifndef CL_NATIVE_VIEWS_H
#define CL_NATIVE_VIEWS_H

#include "native_result.h"

/* A view's two cells: its address and its length in bytes (BC-34). */
typedef struct {
	uint32_t address;
	uint32_t length;
} cl_view;

/* What a reader needs to read an input view in persistent storage. */
typedef struct {
	cl_vm *vm;
	uint32_t offset;
} cl_reader_state;

/*
 * A view that a native reads: its cells, then what the HAL reads it through. It must stay where it was opened, since
 * the descriptor points into it.
 */
typedef struct {
	cl_view view;
	cl_in descriptor;
	cl_reader_state reader;
} cl_input_view;

/*
 * What a writer needs to write an output view in persistent storage. The writer opens its atomic update at the HAL's
 * first write, which comes only once the call can no longer fail (HAL-8), so that an error is never turned into a trap
 * by the update. The update covers the expected length of the result.
 */
typedef struct {
	cl_vm *vm;
	uint32_t offset;
	uint32_t length;
	bool is_open;
} cl_writer_state;

/*
 * A view that a native writes: its cells, then what the HAL writes it through. It must stay where it was opened,
 * since the descriptor points into it.
 */
typedef struct {
	cl_view view;
	cl_out descriptor;
	cl_writer_state writer;
} cl_output_view;

/** Opens input, whose view is set. Returns 0, or a trap if there is no such view. */
int cl_open_input(cl_vm *vm, cl_input_view *input);

/**
 * Opens output, whose view is set, for a result of about expected_length bytes. Returns 0, or a trap if there is no
 * such view. The HAL call that writes it must be followed by cl_close_output.
 */
int cl_open_output(cl_vm *vm, uint32_t expected_length, cl_output_view *output);

/**
 * Takes the status of the HAL call that wrote output, and returns it as a result. It closes the writer's update on
 * success, and aborts it on an error (VEX-28). A trap leaves the update to the VM's cleanup.
 */
int cl_close_output(cl_vm *vm, cl_output_view *output, cl_status status);

/**
 * Writes head, which is in C memory, then the bytes of the view content, each XORed with mask, into the view output:
 * as if content were read whole first (HAL-13), and in persistent storage as one atomic update. Returns 0, a trap, or
 * cl_error(CL_ERR_CAPACITY) if output is too short, and then nothing is written (BP-6, BP-7).
 */
int cl_emit(cl_vm *vm, cl_view output, const uint8_t *head, uint32_t head_length, cl_view content, uint8_t mask);

#endif
