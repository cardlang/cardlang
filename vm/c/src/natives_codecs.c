/*
 * natives_codecs.c - card.cbor, card.tlv and card.der (BP-34 to BP-46). They read through a byte source and write
 * with cl_emit. The formats themselves are in cbor.c and tlv.c.
 */
#include "cbor.h"
#include "native_catalog.h"
#include "tlv.h"
#include "utf8.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

#define BITS_PER_BYTE 8U
#define U32_SIZE      4U
#define INT32_SIGN    0x80000000U

/* The encodings of false and true (BP-39). */
#define CBOR_FALSE 0xF4U
#define CBOR_TRUE  0xF5U

/* The structs that natives write, as the VM lays them out: fields in order, without padding, little-endian. */
enum {
	CBOR_HEAD_MAJOR = 0,
	CBOR_HEAD_ARGUMENT = 1,
	CBOR_HEAD_SIZE = 5,
	CBOR_HEAD_STRUCT_SIZE = 9
};
enum {
	TLV_HEAD_TAG = 0,
	TLV_HEAD_CLASS = 4,
	TLV_HEAD_CONSTRUCTED = 5,
	TLV_HEAD_LENGTH = 6,
	TLV_HEAD_SIZE = 10,
	TLV_HEAD_STRUCT_SIZE = 14
};

static void put_le32(uint8_t *bytes, uint32_t value)
{
	for (uint32_t i = 0; i < U32_SIZE; i++) {
		bytes[i] = (uint8_t)(value >> (BITS_PER_BYTE * i));
	}
}

/* card.cbor.validate, or card.cbor.skip. */
static int measure_cbor(cl_vm *vm, cl_arguments *arguments, uint32_t *result, bool validate)
{
	cl_view data = cl_take_view(arguments);
	cl_byte_source source;
	uint32_t size = 0;
	TRY(cl_source_open(&source, vm, data.address, data.length));
	int outcome =
		cl_source_close(&source, validate ? cl_cbor_validate(&source, &size) : cl_cbor_skip(&source, &size));
	*result = size;
	return outcome;
}

static int read_cbor_head(cl_vm *vm, cl_arguments *arguments)
{
	cl_view data = cl_take_view(arguments);
	uint32_t struct_address = cl_take_scalar(arguments);
	cl_byte_source source;
	cl_cbor_head head;
	TRY(cl_source_open(&source, vm, data.address, data.length));
	TRY(cl_source_close(&source, cl_cbor_read_head(&source, 0, &head)));
	if (head.argument > UINT32_MAX) {
		return cl_error(CL_ERR_UNSUPPORTED);
	}
	uint8_t fields[CBOR_HEAD_STRUCT_SIZE];
	fields[CBOR_HEAD_MAJOR] = (uint8_t)head.major;
	put_le32(fields + CBOR_HEAD_ARGUMENT, (uint32_t)head.argument);
	put_le32(fields + CBOR_HEAD_SIZE, head.size);
	return cl_write(vm, struct_address, fields, sizeof fields);
}

static int write_cbor_head(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t major = cl_take_scalar(arguments);
	uint32_t argument = cl_take_scalar(arguments);
	cl_view output = cl_take_view(arguments);
	cl_view no_content = {0, 0};
	uint8_t head[CL_CBOR_MAX_HEAD];
	if (major == CL_CBOR_SIMPLE && !cl_cbor_is_simple_value(argument)) {
		return cl_error(CL_ERR_MALFORMED);
	}
	uint32_t size = cl_cbor_write_head((cl_cbor_major)major, argument, head);
	TRY(cl_emit(vm, output, head, size, no_content, 0));
	*result = size;
	return 0;
}

static int write_cbor_int(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t value = cl_take_scalar(arguments);
	cl_view output = cl_take_view(arguments);
	cl_view no_content = {0, 0};
	uint8_t head[CL_CBOR_MAX_HEAD];
	uint32_t size;
	if ((value & INT32_SIGN) != 0) {
		/* The argument of a negative integer n is -1 - n, which is ~n. */
		size = cl_cbor_write_head(CL_CBOR_NEGATIVE, ~value, head);
	} else {
		size = cl_cbor_write_head(CL_CBOR_UNSIGNED, value, head);
	}
	TRY(cl_emit(vm, output, head, size, no_content, 0));
	*result = size;
	return 0;
}

static int write_cbor_string(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t major = cl_take_scalar(arguments);
	cl_view string = cl_take_view(arguments);
	cl_view output = cl_take_view(arguments);
	uint8_t head[CL_CBOR_MAX_HEAD];
	if (major != CL_CBOR_BYTES && major != CL_CBOR_TEXT) {
		return cl_error(CL_ERR_MALFORMED);
	}
	if (major == CL_CBOR_TEXT) {
		cl_byte_source source;
		TRY(cl_source_open(&source, vm, string.address, string.length));
		bool is_valid = cl_utf8_is_valid(&source, 0, string.length);
		TRY(cl_source_close(&source, is_valid ? 0 : cl_error(CL_ERR_MALFORMED)));
	}
	uint32_t size = cl_cbor_write_head((cl_cbor_major)major, string.length, head);
	TRY(cl_emit(vm, output, head, size, string, 0));
	*result = size + string.length;
	return 0;
}

static int write_cbor_bool(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t value = cl_take_scalar(arguments);
	cl_view output = cl_take_view(arguments);
	cl_view no_content = {0, 0};
	uint8_t encoded = value != 0 ? CBOR_TRUE : CBOR_FALSE;
	TRY(cl_emit(vm, output, &encoded, 1, no_content, 0));
	*result = 1;
	return 0;
}

static int read_tlv_head(cl_vm *vm, cl_arguments *arguments)
{
	cl_view data = cl_take_view(arguments);
	uint32_t struct_address = cl_take_scalar(arguments);
	cl_byte_source source;
	cl_tlv_head head;
	TRY(cl_source_open(&source, vm, data.address, data.length));
	TRY(cl_source_close(&source, cl_tlv_read_head(&source, 0, source.length, &head)));
	uint8_t fields[TLV_HEAD_STRUCT_SIZE];
	put_le32(fields + TLV_HEAD_TAG, head.tag);
	fields[TLV_HEAD_CLASS] = head.tag_class;
	fields[TLV_HEAD_CONSTRUCTED] = head.constructed ? 1 : 0;
	put_le32(fields + TLV_HEAD_LENGTH, head.length);
	put_le32(fields + TLV_HEAD_SIZE, head.size);
	return cl_write(vm, struct_address, fields, sizeof fields);
}

static int skip_tlv(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	cl_view data = cl_take_view(arguments);
	cl_byte_source source;
	cl_tlv_head head;
	TRY(cl_source_open(&source, vm, data.address, data.length));
	TRY(cl_source_close(&source, cl_tlv_read_head(&source, 0, source.length, &head)));
	*result = head.size + head.length;
	return 0;
}

static int validate_tlv(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	cl_view data = cl_take_view(arguments);
	cl_byte_source source;
	uint32_t size = 0;
	TRY(cl_source_open(&source, vm, data.address, data.length));
	int outcome = cl_source_close(&source, cl_tlv_validate(&source, &size));
	*result = size;
	return outcome;
}

static int write_der_head(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t tag = cl_take_scalar(arguments);
	uint32_t length = cl_take_scalar(arguments);
	cl_view output = cl_take_view(arguments);
	cl_view no_content = {0, 0};
	uint8_t head[CL_DER_MAX_HEAD];
	uint32_t size;
	TRY(cl_der_write_head(tag, length, head, &size));
	TRY(cl_emit(vm, output, head, size, no_content, 0));
	*result = size;
	return 0;
}

/* card.der.write_integer, or card.der.integer_size, which writes nothing. */
static int der_integer(cl_vm *vm, cl_arguments *arguments, uint32_t *result, bool write)
{
	cl_view magnitude = cl_take_view(arguments);
	cl_byte_source source;
	uint8_t head[CL_DER_MAX_INTEGER_HEAD];
	uint32_t head_length;
	uint32_t content_start;
	TRY(cl_source_open(&source, vm, magnitude.address, magnitude.length));
	cl_der_integer_head(&source, head, &head_length, &content_start);
	TRY(cl_source_close(&source, 0));
	cl_view content = {magnitude.address + content_start, magnitude.length - content_start};
	if (write) {
		cl_view output = cl_take_view(arguments);
		TRY(cl_emit(vm, output, head, head_length, content, 0));
	}
	*result = head_length + content.length;
	return 0;
}

int cl_natives_codecs(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result)
{
	cl_arguments arguments = {cells, 0};
	switch (number) {
	case CL_NATIVE_CBOR_VALIDATE:
	case CL_NATIVE_CBOR_SKIP:
		return measure_cbor(vm, &arguments, result, number == CL_NATIVE_CBOR_VALIDATE);
	case CL_NATIVE_CBOR_HEAD:
		return read_cbor_head(vm, &arguments);
	case CL_NATIVE_CBOR_WRITE_HEAD:
		return write_cbor_head(vm, &arguments, result);
	case CL_NATIVE_CBOR_WRITE_INT:
		return write_cbor_int(vm, &arguments, result);
	case CL_NATIVE_CBOR_WRITE_STRING:
		return write_cbor_string(vm, &arguments, result);
	case CL_NATIVE_CBOR_WRITE_BOOL:
		return write_cbor_bool(vm, &arguments, result);
	case CL_NATIVE_TLV_HEAD:
		return read_tlv_head(vm, &arguments);
	case CL_NATIVE_TLV_SKIP:
		return skip_tlv(vm, &arguments, result);
	case CL_NATIVE_TLV_VALIDATE:
		return validate_tlv(vm, &arguments, result);
	case CL_NATIVE_DER_WRITE_HEAD:
		return write_der_head(vm, &arguments, result);
	case CL_NATIVE_DER_WRITE_INTEGER:
	case CL_NATIVE_DER_INTEGER_SIZE:
		return der_integer(vm, &arguments, result, number == CL_NATIVE_DER_WRITE_INTEGER);
	default:
		return CL_TRAP_VM;
	}
}
