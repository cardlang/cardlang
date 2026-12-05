/*
 * native_views.c - the views that natives hand to the HAL, and the output that the native library writes itself
 * (native_views.h).
 */
#include "native_views.h"

#include <string.h>

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

/* How many bytes cl_emit copies through the stack at a time, from persistent storage to persistent storage. */
#define EMIT_CHUNK_SIZE 64U

static cl_status read_persistent(const cl_in *input, uint32_t offset, uint8_t *destination, uint32_t length)
{
	const cl_reader_state *reader = (const cl_reader_state *)input->ctx;
	return cl_hal_read(reader->vm->hal, reader->offset + offset, destination, length);
}

int cl_open_input(cl_vm *vm, cl_input_view *input)
{
	cl_view view = input->view;
	memset(&input->descriptor, 0, sizeof input->descriptor);
	input->descriptor.len = view.length;
	if (CL_TAG(view.address) == CL_R_PERSISTENT) {
		input->reader.vm = vm;
		input->reader.offset = CL_OFF(view.address);
		input->descriptor.read = read_persistent;
		input->descriptor.ctx = &input->reader;
		return 0;
	}
	input->descriptor.ptr = cl_region(vm, view.address, view.length, false);
	return input->descriptor.ptr != NULL ? 0 : CL_TRAP_VM;
}

static cl_status write_persistent(const cl_out *output, uint32_t offset, const uint8_t *source, uint32_t length)
{
	cl_writer_state *writer = (cl_writer_state *)output->ctx;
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

int cl_open_output(cl_vm *vm, uint32_t expected_length, cl_output_view *output)
{
	cl_view view = output->view;
	memset(&output->descriptor, 0, sizeof output->descriptor);
	memset(&output->writer, 0, sizeof output->writer);
	output->descriptor.cap = view.length;
	if (CL_TAG(view.address) == CL_R_PERSISTENT) {
		output->writer.vm = vm;
		output->writer.offset = CL_OFF(view.address);
		output->writer.length = expected_length < view.length ? expected_length : view.length;
		output->descriptor.write = write_persistent;
		output->descriptor.ctx = &output->writer;
		return 0;
	}
	output->descriptor.ptr = cl_region(vm, view.address, view.length, true);
	return output->descriptor.ptr != NULL ? 0 : CL_TRAP_VM;
}

int cl_close_output(cl_vm *vm, cl_output_view *output, cl_status status)
{
	if (output->writer.vm == NULL || !output->writer.is_open) {
		return cl_status_result(status);
	}
	if (status == CL_OK) {
		status = cl_hal_update_end(vm->hal);
		vm->atomic = 0;
	} else if (status < CL_FIRST_TRAP_STATUS) {
		/* The error is the outcome, whatever the abort says. */
		(void)cl_hal_update_abort(vm->hal);
		vm->atomic = 0;
	}
	return cl_status_result(status);
}

static void apply_mask(uint8_t *bytes, uint32_t length, uint8_t mask)
{
	for (uint32_t i = 0; i < length; i++) {
		bytes[i] ^= mask;
	}
}

/* Writes the content, with mask, into the open update at offset, in chunks through the stack. */
static int write_content_in_chunks(cl_vm *vm, uint32_t offset, cl_view content, uint8_t mask)
{
	uint8_t chunk[EMIT_CHUNK_SIZE];
	for (uint32_t done = 0; done < content.length;) {
		uint32_t rest = content.length - done;
		uint32_t chunk_length = rest < sizeof chunk ? rest : (uint32_t)sizeof chunk;
		/* Reads don't see the open update (HAL-20). */
		TRY(cl_read(vm, content.address + done, chunk, chunk_length));
		apply_mask(chunk, chunk_length, mask);
		TRY(cl_status_result(cl_hal_update_write(vm->hal, offset + done, chunk, chunk_length)));
		done += chunk_length;
	}
	memset(chunk, 0, sizeof chunk);
	return 0;
}

/* cl_emit into persistent storage. */
static int emit_persistent(cl_vm *vm, cl_view output, const uint8_t *head, uint32_t head_length, cl_view content,
			   uint8_t mask)
{
	cl_hal *hal = vm->hal;
	uint32_t offset = CL_OFF(output.address);
	TRY(cl_status_result(cl_hal_update_begin(hal, offset, head_length + content.length)));
	vm->atomic = 1;
	if (head_length != 0) {
		TRY(cl_status_result(cl_hal_update_write(hal, offset, head, head_length)));
	}
	TRY(write_content_in_chunks(vm, offset + head_length, content, mask));
	TRY(cl_status_result(cl_hal_update_end(hal)));
	vm->atomic = 0;
	return 0;
}

int cl_emit(cl_vm *vm, cl_view output, const uint8_t *head, uint32_t head_length, cl_view content, uint8_t mask)
{
	if ((uint64_t)head_length + content.length > output.length) {
		return cl_error(CL_ERR_CAPACITY);
	}
	if (CL_TAG(output.address) == CL_R_PERSISTENT) {
		return emit_persistent(vm, output, head, head_length, content, mask);
	}

	uint8_t *destination = cl_region(vm, output.address, head_length + content.length, true);
	if (destination == NULL) {
		return CL_TRAP_VM;
	}
	if (content.length != 0) {
		/* A memmove from RAM, and chunks from PERSISTENT. */
		TRY(cl_read(vm, content.address, destination + head_length, content.length));
	}
	if (mask != 0) {
		apply_mask(destination + head_length, content.length, mask);
	}
	if (head_length != 0) {
		/* After the content, which may overlap the head's bytes. */
		memcpy(destination, head, head_length);
	}
	return 0;
}
