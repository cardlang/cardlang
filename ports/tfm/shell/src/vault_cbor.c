/*
 * vault_cbor.c - the maps in the device vault's messages (vault_cbor.h).
 */
#include "vault_cbor.h"

#include <limits.h>
#include <string.h>

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		cl_vault_status status_of_call = (call);                                                               \
		if (status_of_call != CL_VAULT_OK) {                                                                   \
			return status_of_call;                                                                         \
		}                                                                                                      \
	} while (0)

/* The first byte of an item has its major type in the high 3 bits, and a value or its size in the rest. */
#define TYPE_SHIFT    5U
#define VALUE_MASK    0x1FU
#define LARGEST_VALUE 23U
#define ONE_BYTE      24U
#define TWO_BYTES     25U
#define FOUR_BYTES    26U
#define FALSE_ITEM    0xF4U
#define TRUE_ITEM     0xF5U

/* The major types. */
enum {
	TYPE_UNSIGNED = 0,
	TYPE_BYTES = 2,
	TYPE_TEXT = 3,
	TYPE_MAP = 5
};

static void write_raw(cl_cbor_writer *writer, const void *data, size_t length)
{
	if (writer->is_full || length > writer->room) {
		writer->is_full = true;
		return;
	}
	memcpy(writer->next, data, length);
	writer->next += length;
	writer->room -= length;
}

static void write_byte(cl_cbor_writer *writer, uint32_t value)
{
	uint8_t byte = (uint8_t)value;

	write_raw(writer, &byte, sizeof byte);
}

/* Writes the head of an item in its shortest form: a number, or how much follows. */
static void write_head(cl_cbor_writer *writer, uint32_t major_type, uint32_t value)
{
	uint32_t size_code = FOUR_BYTES;

	if (value <= LARGEST_VALUE) {
		write_byte(writer, major_type << TYPE_SHIFT | value);
		return;
	}
	if (value <= UINT8_MAX) {
		size_code = ONE_BYTE;
	} else if (value <= UINT16_MAX) {
		size_code = TWO_BYTES;
	}

	write_byte(writer, major_type << TYPE_SHIFT | size_code);
	for (uint32_t bytes_left = 1U << (size_code - ONE_BYTE); bytes_left > 0U; bytes_left--) {
		write_byte(writer, value >> (CHAR_BIT * (bytes_left - 1U)));
	}
}

static void write_key(cl_cbor_writer *writer)
{
	writer->key++;
	write_head(writer, TYPE_UNSIGNED, writer->key);
}

static void write_string(cl_cbor_writer *writer, uint32_t major_type, const void *data, size_t length)
{
	if (length > writer->room) {
		writer->is_full = true;
		return;
	}
	write_key(writer);
	write_head(writer, major_type, (uint32_t)length);
	write_raw(writer, data, length);
}

void cl_cbor_write_map(cl_cbor_writer *writer, uint32_t entry_count)
{
	write_head(writer, TYPE_MAP, entry_count);
}

void cl_cbor_write_number(cl_cbor_writer *writer, uint32_t value)
{
	write_key(writer);
	write_head(writer, TYPE_UNSIGNED, value);
}

void cl_cbor_write_bytes(cl_cbor_writer *writer, const uint8_t *data, size_t length)
{
	write_string(writer, TYPE_BYTES, data, length);
}

void cl_cbor_write_text(cl_cbor_writer *writer, const char *text)
{
	write_string(writer, TYPE_TEXT, text, strlen(text));
}

static cl_vault_status read_byte(cl_cbor_reader *reader, uint8_t *value)
{
	if (reader->length == 0U) {
		return CL_VAULT_BAD_ANSWER;
	}
	*value = *reader->next;
	reader->next++;
	reader->length--;
	return CL_VAULT_OK;
}

/* Reads the head of an item of this major type: a number, or how much follows. */
static cl_vault_status read_head(cl_cbor_reader *reader, uint32_t major_type, uint32_t *value)
{
	uint8_t first;
	size_t extra_bytes;

	TRY(read_byte(reader, &first));
	if ((uint32_t)first >> TYPE_SHIFT != major_type) {
		return CL_VAULT_BAD_ANSWER;
	}

	*value = first & VALUE_MASK;
	if (*value <= LARGEST_VALUE) {
		return CL_VAULT_OK;
	}
	if (*value > FOUR_BYTES) {
		return CL_VAULT_BAD_ANSWER;
	}

	extra_bytes = (size_t)1 << (*value - ONE_BYTE);
	*value = 0;
	for (size_t i = 0; i < extra_bytes; i++) {
		uint8_t byte;

		TRY(read_byte(reader, &byte));
		*value = (*value << CHAR_BIT) | byte;
	}
	return CL_VAULT_OK;
}

static cl_vault_status read_key(cl_cbor_reader *reader)
{
	uint32_t key;

	reader->key++;
	TRY(read_head(reader, TYPE_UNSIGNED, &key));
	return key == reader->key ? CL_VAULT_OK : CL_VAULT_BAD_ANSWER;
}

static cl_vault_status read_string(cl_cbor_reader *reader, uint32_t major_type, cl_vault_bytes *data)
{
	uint32_t length;

	TRY(read_key(reader));
	TRY(read_head(reader, major_type, &length));
	if (length > reader->length) {
		return CL_VAULT_BAD_ANSWER;
	}
	data->data = reader->next;
	data->length = length;
	reader->next += length;
	reader->length -= length;
	return CL_VAULT_OK;
}

cl_vault_status cl_cbor_read_map(cl_cbor_reader *reader, uint32_t entry_count)
{
	uint32_t count;

	TRY(read_head(reader, TYPE_MAP, &count));
	return count == entry_count ? CL_VAULT_OK : CL_VAULT_BAD_ANSWER;
}

cl_vault_status cl_cbor_read_number(cl_cbor_reader *reader, uint32_t *value)
{
	TRY(read_key(reader));
	return read_head(reader, TYPE_UNSIGNED, value);
}

cl_vault_status cl_cbor_read_bool(cl_cbor_reader *reader, bool *value)
{
	uint8_t byte;

	TRY(read_key(reader));
	TRY(read_byte(reader, &byte));
	*value = byte == TRUE_ITEM;
	return *value || byte == FALSE_ITEM ? CL_VAULT_OK : CL_VAULT_BAD_ANSWER;
}

cl_vault_status cl_cbor_read_bytes(cl_cbor_reader *reader, cl_vault_bytes *data)
{
	return read_string(reader, TYPE_BYTES, data);
}

cl_vault_status cl_cbor_read_text(cl_cbor_reader *reader, char *text, size_t size)
{
	cl_vault_bytes data;

	TRY(read_string(reader, TYPE_TEXT, &data));
	if (data.length >= size) {
		return CL_VAULT_BAD_ANSWER;
	}
	memcpy(text, data.data, data.length);
	text[data.length] = '\0';
	return CL_VAULT_OK;
}

cl_vault_status cl_cbor_read_end(const cl_cbor_reader *reader)
{
	return reader->length == 0U ? CL_VAULT_OK : CL_VAULT_BAD_ANSWER;
}
