/*
 * journal_record.c - the headers and records of the journal as bytes (JNL-7 to JNL-9). Integers are little-endian.
 */
#include <limits.h>
#include <string.h>

#include "journal_internal.h"

/* The IEEE 802.3 polynomial, reflected. */
#define CRC32_POLYNOMIAL 0xEDB88320U

#define MAGIC_BYTES 4U

/* What reserved bytes hold. */
#define RESERVED_8  0xFFU
#define RESERVED_16 0xFFFFU
#define RESERVED_32 0xFFFFFFFFU

static const uint8_t PAGE_MAGIC[MAGIC_BYTES] = {'C', 'L', 'J', 'P'};
static const uint8_t LOG_MAGIC[MAGIC_BYTES] = {'C', 'L', 'J', 'L'};

/* The page header (JNL-7). Its CRC covers the bytes before it. The magic is at 0. */
enum {
	PAGE_LAYOUT = 4,
	PAGE_NUMBER = 8,
	PAGE_VERSION = 12,
	PAGE_APPLIED = 16,
	PAGE_DATA_CRC = 20,
	PAGE_RESERVED = 24,
	PAGE_CRC = 28
};

/* The header of a log sector (JNL-8). */
enum {
	LOG_LAYOUT = 4,
	LOG_NUMBER = 8,
	LOG_CRC = 12
};

/* A segment (JNL-9). Its CRC covers the header before it, and the data. The data comes after the header. */
enum {
	SEGMENT_TYPE = 0,
	SEGMENT_FLAGS = 1,
	SEGMENT_PARTITION = 2,
	SEGMENT_TAG = 4,
	SEGMENT_OFFSET = 8,
	SEGMENT_LENGTH = 12,
	SEGMENT_UPDATE = 14,
	SEGMENT_CRC = 16
};
#define SEGMENT_IS_COMMIT 1U

/* The other records, which have the same shape: a 16-bit number, and two of 32 bits (JNL-9). */
enum {
	SMALL_TYPE = 0,
	SMALL_RESERVED = 1,
	SMALL_NUMBER = 2,
	SMALL_FIRST = 4,
	SMALL_SECOND = 8,
	SMALL_CRC = 12
};

uint32_t cl_crc32(uint32_t crc, const uint8_t *bytes, uint32_t length)
{
	crc = ~crc;
	for (uint32_t i = 0; i < length; i++) {
		crc ^= bytes[i];
		for (int j = 0; j < CHAR_BIT; j++) {
			crc = (crc & 1U) != 0 ? (crc >> 1) ^ CRC32_POLYNOMIAL : crc >> 1;
		}
	}
	return ~crc;
}

static void put_le16(uint8_t *out, uint32_t value)
{
	out[0] = (uint8_t)value;
	out[1] = (uint8_t)(value >> CHAR_BIT);
}

static void put_le32(uint8_t *out, uint32_t value)
{
	for (size_t i = 0; i < sizeof value; i++) {
		out[i] = (uint8_t)value;
		value >>= CHAR_BIT;
	}
}

static uint32_t get_le16(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << CHAR_BIT);
}

static uint32_t get_le32(const uint8_t *bytes)
{
	uint32_t value = 0;

	for (size_t i = sizeof value; i > 0; i--) {
		value = (value << CHAR_BIT) | bytes[i - 1];
	}
	return value;
}

uint32_t cl_crc32_word(uint32_t crc, uint32_t word)
{
	uint8_t bytes[sizeof word];

	put_le32(bytes, word);
	return cl_crc32(crc, bytes, sizeof bytes);
}

/* Fills up the last program unit of size bytes, and returns the size with the padding. */
static uint32_t pad(const cl_journal *journal, uint8_t *out, uint32_t size)
{
	uint32_t padded = cl_round_up(journal, size);

	memset(out + size, journal->flash.erase_value, padded - size);
	return padded;
}

uint32_t cl_encode_page_header(const cl_journal *journal, const cl_page_header *header, uint8_t *out)
{
	memcpy(out, PAGE_MAGIC, MAGIC_BYTES);
	put_le32(out + PAGE_LAYOUT, journal->layout_id);
	put_le32(out + PAGE_NUMBER, header->page);
	put_le32(out + PAGE_VERSION, header->version);
	put_le32(out + PAGE_APPLIED, header->applied);
	put_le32(out + PAGE_DATA_CRC, header->data_crc);
	put_le32(out + PAGE_RESERVED, RESERVED_32);
	put_le32(out + PAGE_CRC, cl_crc32(0, out, PAGE_CRC));
	return pad(journal, out, CL_PAGE_HEADER_BYTES);
}

bool cl_decode_page_header(const uint8_t *bytes, cl_page_header *header, uint32_t *layout_id)
{
	if (memcmp(bytes, PAGE_MAGIC, MAGIC_BYTES) != 0 || cl_crc32(0, bytes, PAGE_CRC) != get_le32(bytes + PAGE_CRC)) {
		return false;
	}

	*layout_id = get_le32(bytes + PAGE_LAYOUT);
	header->page = get_le32(bytes + PAGE_NUMBER);
	header->version = get_le32(bytes + PAGE_VERSION);
	header->applied = get_le32(bytes + PAGE_APPLIED);
	header->data_crc = get_le32(bytes + PAGE_DATA_CRC);
	return true;
}

uint32_t cl_encode_confirmation(const cl_journal *journal, const uint8_t *page_header, uint8_t *out)
{
	memcpy(out, page_header + PAGE_CRC, CL_CONFIRMATION_BYTES);
	return pad(journal, out, CL_CONFIRMATION_BYTES);
}

uint32_t cl_log_header_crc(const uint8_t *bytes)
{
	return get_le32(bytes + LOG_CRC);
}

void cl_tie(uint8_t *record, uint32_t header_crc)
{
	uint8_t *field = record + (record[0] == CL_RECORD_SEGMENT ? SEGMENT_CRC : SMALL_CRC);

	put_le32(field, get_le32(field) ^ header_crc);
}

uint32_t cl_encode_log_header(const cl_journal *journal, uint32_t number, uint8_t *out)
{
	memcpy(out, LOG_MAGIC, MAGIC_BYTES);
	put_le32(out + LOG_LAYOUT, journal->layout_id);
	put_le32(out + LOG_NUMBER, number);
	put_le32(out + LOG_CRC, cl_crc32(0, out, LOG_CRC));
	return pad(journal, out, CL_LOG_HEADER_BYTES);
}

bool cl_decode_log_header(const uint8_t *bytes, uint32_t *number, uint32_t *layout_id)
{
	if (memcmp(bytes, LOG_MAGIC, MAGIC_BYTES) != 0 || cl_crc32(0, bytes, LOG_CRC) != get_le32(bytes + LOG_CRC)) {
		return false;
	}

	*layout_id = get_le32(bytes + LOG_LAYOUT);
	*number = get_le32(bytes + LOG_NUMBER);
	return true;
}

/* The CRC of a segment whose header and data are in memory, one after the other. */
static uint32_t segment_crc(const uint8_t *bytes, uint32_t length)
{
	return cl_crc32(cl_crc32(0, bytes, SEGMENT_CRC), bytes + CL_SEGMENT_HEADER, length);
}

uint32_t cl_encode_segment(const cl_journal *journal, cl_record *segment, const uint8_t *data, uint8_t *out)
{
	out[SEGMENT_TYPE] = CL_RECORD_SEGMENT;
	out[SEGMENT_FLAGS] = segment->is_commit ? SEGMENT_IS_COMMIT : 0;
	put_le16(out + SEGMENT_PARTITION, segment->partition);
	put_le32(out + SEGMENT_TAG, segment->tag);
	put_le32(out + SEGMENT_OFFSET, segment->offset);
	put_le16(out + SEGMENT_LENGTH, segment->length);
	put_le16(out + SEGMENT_UPDATE, segment->update);
	memcpy(out + CL_SEGMENT_HEADER, data, segment->length);

	segment->crc = segment_crc(out, segment->length);
	put_le32(out + SEGMENT_CRC, segment->crc);
	return pad(journal, out, CL_SEGMENT_HEADER + segment->length);
}

static uint32_t encode_small(const cl_journal *journal, cl_record_type type, uint32_t number, uint32_t first,
			     uint32_t second, uint8_t *out)
{
	out[SMALL_TYPE] = (uint8_t)type;
	out[SMALL_RESERVED] = RESERVED_8;
	put_le16(out + SMALL_NUMBER, number);
	put_le32(out + SMALL_FIRST, first);
	put_le32(out + SMALL_SECOND, second);
	put_le32(out + SMALL_CRC, cl_crc32(0, out, SMALL_CRC));
	return pad(journal, out, CL_SMALL_RECORD_BYTES);
}

uint32_t cl_encode_commit(const cl_journal *journal, uint32_t tag, uint32_t count, uint32_t segments_crc, uint8_t *out)
{
	return encode_small(journal, CL_RECORD_COMMIT, count, tag, segments_crc, out);
}

uint32_t cl_encode_cancel(const cl_journal *journal, uint32_t tag, uint32_t update, uint8_t *out)
{
	return encode_small(journal, CL_RECORD_CANCEL, update, tag, RESERVED_32, out);
}

uint32_t cl_encode_retry(const cl_journal *journal, uint32_t number, uint32_t position, uint8_t *out)
{
	return encode_small(journal, CL_RECORD_RETRY, position, number, RESERVED_32, out);
}

uint32_t cl_encode_seal(const cl_journal *journal, uint32_t tag, uint8_t *out)
{
	return encode_small(journal, CL_RECORD_SEAL, RESERVED_16, tag, RESERVED_32, out);
}

uint32_t cl_encode_stop(const cl_journal *journal, uint8_t *out)
{
	return encode_small(journal, CL_RECORD_STOP, RESERVED_16, RESERVED_32, RESERVED_32, out);
}

/* The CRC that the records of a log sector are tied to. */
static uint32_t tied_to(const cl_journal *journal, cl_log_place place)
{
	return journal->log[place.log_sector].header_crc;
}

/* Whether size bytes from a place are still in its sector. */
static bool fits(const cl_journal *journal, cl_log_place place, uint32_t size)
{
	return place.position + size <= journal->flash.sector_size;
}

/* The rest of a segment, whose header is in memory. */
static cl_journal_status read_segment(cl_journal *journal, cl_log_place place, const uint8_t *header, cl_record *record)
{
	uint32_t length = get_le16(header + SEGMENT_LENGTH);
	uint32_t size = cl_round_up(journal, CL_SEGMENT_HEADER + length);
	uint32_t crc = cl_crc32(0, header, SEGMENT_CRC);

	record->partition = get_le16(header + SEGMENT_PARTITION);
	if (length > journal->layout.staging_size || !fits(journal, place, size) ||
	    record->partition >= journal->layout.partition_count) {
		return CL_JOURNAL_OK;
	}

	TRY(cl_flash_crc(journal, cl_log_address(journal, place) + CL_SEGMENT_HEADER, length, &crc));
	if (crc != (get_le32(header + SEGMENT_CRC) ^ tied_to(journal, place))) {
		return CL_JOURNAL_OK;
	}

	record->tag = get_le32(header + SEGMENT_TAG);
	record->update = get_le16(header + SEGMENT_UPDATE);
	record->offset = get_le32(header + SEGMENT_OFFSET);
	record->length = length;
	record->crc = crc;
	record->is_commit = (header[SEGMENT_FLAGS] & SEGMENT_IS_COMMIT) != 0;
	record->size = size;
	return CL_JOURNAL_OK;
}

static void decode_small(const cl_journal *journal, cl_log_place place, const uint8_t *bytes, cl_record *record)
{
	uint32_t number = get_le16(bytes + SMALL_NUMBER);
	uint32_t first = get_le32(bytes + SMALL_FIRST);

	if (!fits(journal, place, journal->small_record_size) ||
	    cl_crc32(0, bytes, SMALL_CRC) != (get_le32(bytes + SMALL_CRC) ^ tied_to(journal, place))) {
		return;
	}

	switch (record->type) {
	case CL_RECORD_COMMIT:
		record->tag = first;
		record->segment_count = number;
		record->segments_crc = get_le32(bytes + SMALL_SECOND);
		break;
	case CL_RECORD_CANCEL:
		record->tag = first;
		record->update = number;
		break;
	case CL_RECORD_RETRY:
		record->original_number = first;
		record->original_position = number;
		break;
	case CL_RECORD_SEAL:
		record->tag = first;
		break;
	case CL_RECORD_STOP:
		break;
	default:
		return;
	}
	record->size = journal->small_record_size;
}

cl_journal_status cl_read_record(cl_journal *journal, cl_log_place place, cl_record *record)
{
	uint8_t header[CL_SEGMENT_HEADER];
	uint32_t address = cl_log_address(journal, place);
	bool is_blank;

	memset(record, 0, sizeof *record);

	if (!fits(journal, place, journal->flash.program_unit)) {
		return CL_JOURNAL_OK;
	}
	TRY(cl_flash_is_blank(journal, address, &is_blank));
	if (is_blank || !fits(journal, place, CL_SMALL_RECORD_BYTES)) {
		return CL_JOURNAL_OK;
	}

	TRY(cl_flash_read(journal, address, header, CL_SMALL_RECORD_BYTES));
	record->type = (cl_record_type)header[0];

	if (record->type != CL_RECORD_SEGMENT) {
		decode_small(journal, place, header, record);
		return CL_JOURNAL_OK;
	}
	if (!fits(journal, place, CL_SEGMENT_HEADER)) {
		return CL_JOURNAL_OK;
	}
	TRY(cl_flash_read(journal, address, header, CL_SEGMENT_HEADER));
	return read_segment(journal, place, header, record);
}
