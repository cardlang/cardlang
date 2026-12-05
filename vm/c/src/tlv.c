/*
 * tlv.c - BER-TLV and DER (tlv.h). It follows the reference, src/cardlang/platform/testtlv.py, which is recursive.
 * Here, the ends of the objects that are open are on a stack of fixed size.
 */
#include "tlv.h"

#include "native_result.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

#define BITS_PER_BYTE 8U

/* How many levels validate must support, the outermost object included (BP-44). */
#define MAX_DEPTH 16U

/* The first byte of a tag: the class in the upper 2 bits, then whether it's constructed, then the tag number. */
#define CLASS_SHIFT     6U
#define CONSTRUCTED     0x20U
#define TAG_NUMBER_MASK 0x1FU /* all ones: more bytes of the tag follow */
#define MORE_TAG_BYTES  0x80U /* set in each subsequent byte of the tag but the last */
#define MAX_TAG_BYTES   4U

/* The first byte of a length: the length itself, or LONG_LENGTH with the number of bytes that follow. */
#define LONG_LENGTH      0x80U /* alone, an indefinite length */
#define RESERVED_LENGTH  0xFFU
#define MAX_LENGTH_BYTES 4U

#define INTEGER_TAG  0x02U
#define INTEGER_SIGN 0x80U

/* The number of count bytes at position, big-endian. */
static uint32_t read_big_endian(cl_byte_source *source, uint32_t position, uint32_t count)
{
	uint32_t value = 0;
	for (uint32_t i = 0; i < count; i++) {
		value = (value << BITS_PER_BYTE) | cl_source_byte(source, position + i);
	}
	return value;
}

/* Writes the lowest count bytes of value, big-endian. A value has at most 4, which GCC must be told. */
static void write_big_endian(uint8_t *bytes, uint32_t count, uint32_t value)
{
	for (uint32_t i = 0; i < count && i < sizeof value; i++) {
		bytes[i] = (uint8_t)(value >> (BITS_PER_BYTE * (count - 1 - i)));
	}
}

/* How many bytes value needs, at least 1. */
static uint32_t significant_bytes(uint32_t value)
{
	uint32_t count = 1;
	for (uint32_t rest = value >> BITS_PER_BYTE; rest != 0; rest >>= BITS_PER_BYTE) {
		count++;
	}
	return count;
}

/* Finds how many bytes the tag at start has, with available bytes from there on, at least 1. */
static int find_tag_size(cl_byte_source *source, uint32_t start, uint32_t available, uint32_t *size)
{
	uint32_t tag_size = 1;
	if ((cl_source_byte(source, start) & TAG_NUMBER_MASK) != TAG_NUMBER_MASK) {
		*size = tag_size;
		return 0;
	}
	for (;;) {
		if (tag_size >= available) {
			return cl_error(CL_ERR_MALFORMED);
		}
		tag_size++;
		if ((cl_source_byte(source, start + tag_size - 1) & MORE_TAG_BYTES) == 0) {
			*size = tag_size;
			return 0;
		}
	}
}

/* Reads the length at position, with available bytes from there on, and how many bytes it has. */
static int read_length(cl_byte_source *source, uint32_t position, uint32_t available, uint32_t *length, uint32_t *size)
{
	if (available == 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	uint8_t first = cl_source_byte(source, position);
	if (first < LONG_LENGTH) {
		*length = first;
		*size = 1;
		return 0;
	}
	if (first == LONG_LENGTH || first == RESERVED_LENGTH) {
		return cl_error(CL_ERR_MALFORMED);
	}
	if (first > LONG_LENGTH + MAX_LENGTH_BYTES) {
		return cl_error(CL_ERR_UNSUPPORTED);
	}
	uint32_t length_bytes = first - LONG_LENGTH;
	if (length_bytes > available - 1) {
		return cl_error(CL_ERR_MALFORMED);
	}
	*length = read_big_endian(source, position + 1, length_bytes);
	*size = 1 + length_bytes;
	return 0;
}

int cl_tlv_read_head(cl_byte_source *source, uint32_t start, uint32_t end, cl_tlv_head *head)
{
	uint32_t available = end - start;
	if (available == 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	uint32_t tag_size;
	TRY(find_tag_size(source, start, available, &tag_size));
	if (tag_size > MAX_TAG_BYTES) {
		return cl_error(CL_ERR_UNSUPPORTED);
	}
	uint32_t tag = read_big_endian(source, start, tag_size);

	uint32_t length;
	uint32_t length_size;
	TRY(read_length(source, start + tag_size, available - tag_size, &length, &length_size));
	uint32_t size = tag_size + length_size;
	if (length > available - size) {
		return cl_error(CL_ERR_MALFORMED);
	}

	uint8_t first = cl_source_byte(source, start);
	head->tag = tag;
	head->tag_class = (uint8_t)(first >> CLASS_SHIFT);
	head->constructed = (first & CONSTRUCTED) != 0;
	head->length = length;
	head->size = size;
	return 0;
}

int cl_tlv_validate(cl_byte_source *source, uint32_t *size)
{
	uint32_t ends[MAX_DEPTH];
	uint32_t depth = 0;
	uint32_t position = 0;
	uint32_t first_size = 0;
	for (;;) {
		if (depth + 1 > MAX_DEPTH) {
			return cl_error(CL_ERR_UNSUPPORTED);
		}
		cl_tlv_head head;
		TRY(cl_tlv_read_head(source, position, depth != 0 ? ends[depth - 1] : source->length, &head));
		if (depth == 0) {
			first_size = head.size + head.length;
		}
		if (head.constructed && head.length > 0) {
			/* Its content comes next, and ends where the object does. */
			ends[depth] = position + head.size + head.length;
			depth++;
			position += head.size;
			continue;
		}
		position += head.size + head.length;
		while (depth != 0 && position == ends[depth - 1]) {
			depth--;
		}
		if (depth == 0) {
			*size = first_size;
			return 0;
		}
	}
}

/* Writes a DER length, in its shortest form, and returns its size. */
static uint32_t write_der_length(uint32_t length, uint8_t *output)
{
	if (length < LONG_LENGTH) {
		output[0] = (uint8_t)length;
		return 1;
	}
	uint32_t length_bytes = significant_bytes(length);
	output[0] = (uint8_t)(LONG_LENGTH | length_bytes);
	write_big_endian(output + 1, length_bytes, length);
	return 1 + length_bytes;
}

/* Whether the bytes of a tag, without leading zero bytes, are a well-formed BER-TLV tag (BP-42). */
static bool is_well_formed_tag(const uint8_t *tag, uint32_t size)
{
	bool continues = (tag[0] & TAG_NUMBER_MASK) == TAG_NUMBER_MASK;
	if (continues != (size > 1)) {
		return false;
	}
	for (uint32_t i = 1; i + 1 < size; i++) {
		if ((tag[i] & MORE_TAG_BYTES) == 0) {
			return false;
		}
	}
	return size == 1 || (tag[size - 1] & MORE_TAG_BYTES) == 0;
}

int cl_der_write_head(uint32_t tag, uint32_t length, uint8_t head[CL_DER_MAX_HEAD], uint32_t *size)
{
	if (tag == 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	uint32_t tag_size = significant_bytes(tag);
	write_big_endian(head, tag_size, tag);
	if (!is_well_formed_tag(head, tag_size)) {
		return cl_error(CL_ERR_MALFORMED);
	}
	*size = tag_size + write_der_length(length, head + tag_size);
	return 0;
}

void cl_der_integer_head(cl_byte_source *magnitude, uint8_t head[CL_DER_MAX_INTEGER_HEAD], uint32_t *head_length,
			 uint32_t *content_start)
{
	uint32_t start = 0;
	while (start < magnitude->length && cl_source_byte(magnitude, start) == 0) {
		start++;
	}
	uint32_t content_length = magnitude->length - start;
	/* A magnitude of 0, or one whose top bit is set, needs a 0x00 byte, so that it reads as positive. */
	bool needs_pad = content_length == 0 || (cl_source_byte(magnitude, start) & INTEGER_SIGN) != 0;

	head[0] = INTEGER_TAG;
	uint32_t size = 1 + write_der_length(content_length + (needs_pad ? 1U : 0U), head + 1);
	if (needs_pad) {
		head[size] = 0x00;
		size++;
	}
	*head_length = size;
	*content_start = start;
}
