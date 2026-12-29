/*
 * vault_client.c - the client of the device vault (vault_client.h). The messages are those of
 * examples/device-vault/README.md, and the calls those of cardlang_tfm.h.
 */
#include "vault_client.h"

#include <limits.h>
#include <stddef.h>
#include <string.h>

#include "psa/client.h"
#include "psa_manifest/sid.h"
#include "cardlang_tfm.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		cl_vault_status status_of_call = (call);                                                               \
		if (status_of_call != CL_VAULT_OK) {                                                                   \
			return status_of_call;                                                                         \
		}                                                                                                      \
	} while (0)

#define VAULT_NAME "device-vault"

/* An applet's entry in the answer to CARDLANG_TFM_APPLETS: its binding, its state, a SHA-256, then its name. */
#define ENTRY_STATE       1U
#define ENTRY_NAME_LENGTH 34U
#define ENTRY_NAME        35U

/* A command's request: the applet, the room for the response in two bytes, then the vault's own message. */
#define REQUEST_APPLET        0U
#define REQUEST_CAPACITY_LOW  1U
#define REQUEST_CAPACITY_HIGH 2U
#define REQUEST_HEAD          3U

/* The raw binding's envelope (BP-53): a category, a two-byte code, then the data. */
#define ENVELOPE_CATEGORY  0U
#define ENVELOPE_CODE_HIGH 1U
#define ENVELOPE_CODE_LOW  2U
#define ENVELOPE_HEAD      3U

/* The categories of an envelope that the client tells apart. */
enum {
	CATEGORY_OK = 0,
	CATEGORY_APPLICATION_ERROR = 1
};

/* The vault's commands. */
enum {
	COMMAND_GET_INFO = 0x01
};

/* The keys of getInfo's answer. */
enum {
	INFO_VERSION = 1,
	INFO_LOCKED = 2,
	INFO_SIGNATURE_COUNT = 3,
	INFO_COUNTER_COUNT = 4,
	INFO_PCR_COUNT = 5,
	INFO_ENTRIES = 5
};

/* CBOR (RFC 8949): the first byte of an item has its major type in the high 3 bits, and a value or its size in the
 * rest. */
#define CBOR_TYPE_SHIFT    5U
#define CBOR_VALUE_MASK    0x1FU
#define CBOR_LARGEST_VALUE 23U
#define CBOR_ONE_BYTE      24U
#define CBOR_FOUR_BYTES    26U
#define CBOR_UNSIGNED      0U
#define CBOR_TEXT          3U
#define CBOR_MAP           5U
#define CBOR_FALSE         0xF4U
#define CBOR_TRUE          0xF5U

/* What is left to read of an answer. */
typedef struct {
	const uint8_t *next;
	size_t length;
} cbor_reader;

static cl_vault_status read_byte(cbor_reader *reader, uint8_t *value)
{
	if (reader->length == 0U) {
		return CL_VAULT_BAD_ANSWER;
	}
	*value = *reader->next;
	reader->next++;
	reader->length--;
	return CL_VAULT_OK;
}

/* Reads the head of an item of this major type: a number, or how many entries follow. */
static cl_vault_status read_head(cbor_reader *reader, uint8_t major_type, uint32_t *value)
{
	uint8_t first;
	size_t extra_bytes;

	TRY(read_byte(reader, &first));
	if (first >> CBOR_TYPE_SHIFT != major_type) {
		return CL_VAULT_BAD_ANSWER;
	}

	*value = first & CBOR_VALUE_MASK;
	if (*value <= CBOR_LARGEST_VALUE) {
		return CL_VAULT_OK;
	}
	if (*value > CBOR_FOUR_BYTES) {
		return CL_VAULT_BAD_ANSWER;
	}

	extra_bytes = (size_t)1 << (*value - CBOR_ONE_BYTE);
	*value = 0;
	for (size_t i = 0; i < extra_bytes; i++) {
		uint8_t byte;

		TRY(read_byte(reader, &byte));
		*value = (*value << CHAR_BIT) | byte;
	}
	return CL_VAULT_OK;
}

static cl_vault_status expect_number(cbor_reader *reader, uint8_t major_type, uint32_t expected)
{
	uint32_t value;

	TRY(read_head(reader, major_type, &value));
	return value == expected ? CL_VAULT_OK : CL_VAULT_BAD_ANSWER;
}

static cl_vault_status read_number_at(cbor_reader *reader, uint32_t key, uint32_t *value)
{
	TRY(expect_number(reader, CBOR_UNSIGNED, key));
	return read_head(reader, CBOR_UNSIGNED, value);
}

static cl_vault_status read_bool_at(cbor_reader *reader, uint32_t key, bool *value)
{
	uint8_t byte;

	TRY(expect_number(reader, CBOR_UNSIGNED, key));
	TRY(read_byte(reader, &byte));
	*value = byte == CBOR_TRUE;
	return *value || byte == CBOR_FALSE ? CL_VAULT_OK : CL_VAULT_BAD_ANSWER;
}

/* Reads a text, and ends it with a 0. A text that doesn't fit is a bad answer. */
static cl_vault_status read_text_at(cbor_reader *reader, uint32_t key, char *text, size_t size)
{
	uint32_t length;

	TRY(expect_number(reader, CBOR_UNSIGNED, key));
	TRY(read_head(reader, CBOR_TEXT, &length));
	if (length > reader->length || length >= size) {
		return CL_VAULT_BAD_ANSWER;
	}
	memcpy(text, reader->next, length);
	text[length] = '\0';
	reader->next += length;
	reader->length -= length;
	return CL_VAULT_OK;
}

/* Calls the partition with the first bytes of the request buffer. The answer is in the response buffer. */
static cl_vault_status call_partition(cl_vault *vault, int32_t type, size_t request_length, size_t *response_length)
{
	psa_invec input = {vault->request, request_length};
	psa_outvec output = {vault->response, sizeof vault->response};

	vault->service_status = psa_call(CARDLANG_SERVICE_HANDLE, type, &input, 1, &output, 1);
	if (vault->service_status != PSA_SUCCESS) {
		return CL_VAULT_NOT_CALLED;
	}
	*response_length = output.len;
	return CL_VAULT_OK;
}

/* A call that runs the vault. The answer's data follows the envelope's head in the response buffer. */
static cl_vault_status run_vault(cl_vault *vault, int32_t type, size_t request_length, cbor_reader *data)
{
	size_t length = 0;

	vault->request[REQUEST_APPLET] = vault->applet;
	TRY(call_partition(vault, type, request_length, &length));
	if (length < ENVELOPE_HEAD) {
		return CL_VAULT_BAD_ANSWER;
	}

	if (vault->response[ENVELOPE_CATEGORY] == CATEGORY_APPLICATION_ERROR) {
		vault->error_code = (uint16_t)((uint32_t)vault->response[ENVELOPE_CODE_HIGH] << CHAR_BIT |
					       vault->response[ENVELOPE_CODE_LOW]);
		return CL_VAULT_REFUSED;
	}
	if (vault->response[ENVELOPE_CATEGORY] != CATEGORY_OK) {
		return CL_VAULT_BAD_ANSWER;
	}

	data->next = &vault->response[ENVELOPE_HEAD];
	data->length = length - ENVELOPE_HEAD;
	return CL_VAULT_OK;
}

/* Sends the vault a message that is a command byte alone. */
static cl_vault_status send_command(cl_vault *vault, uint8_t command, cbor_reader *data)
{
	uint32_t capacity = (uint32_t)(sizeof vault->response - CARDLANG_TFM_HEADROOM);

	vault->request[REQUEST_CAPACITY_LOW] = (uint8_t)capacity;
	vault->request[REQUEST_CAPACITY_HIGH] = (uint8_t)(capacity >> CHAR_BIT);
	vault->request[REQUEST_HEAD] = command;
	return run_vault(vault, CARDLANG_TFM_COMMAND, REQUEST_HEAD + 1U, data);
}

/* Finds the vault in the partition's applet table by its name, and gives its state there. */
static cl_vault_status find_vault(cl_vault *vault, uint8_t *state)
{
	const uint8_t *entry = vault->response;
	size_t length = 0;

	TRY(call_partition(vault, CARDLANG_TFM_APPLETS, 0, &length));

	vault->applet = 0;
	while (length >= ENTRY_NAME && length - ENTRY_NAME >= entry[ENTRY_NAME_LENGTH]) {
		size_t name_length = entry[ENTRY_NAME_LENGTH];

		if (name_length == sizeof VAULT_NAME - 1U && memcmp(&entry[ENTRY_NAME], VAULT_NAME, name_length) == 0) {
			*state = entry[ENTRY_STATE];
			return CL_VAULT_OK;
		}
		entry += ENTRY_NAME + name_length;
		length -= ENTRY_NAME + name_length;
		vault->applet++;
	}
	return CL_VAULT_UNAVAILABLE;
}

cl_vault_status cl_vault_open(cl_vault *vault)
{
	uint8_t state;

	TRY(find_vault(vault, &state));
	return state == CARDLANG_TFM_INSTALLED ? CL_VAULT_OK : CL_VAULT_UNAVAILABLE;
}

cl_vault_status cl_vault_get_info(cl_vault *vault, cl_vault_info *info)
{
	cbor_reader answer;

	TRY(send_command(vault, COMMAND_GET_INFO, &answer));
	TRY(expect_number(&answer, CBOR_MAP, INFO_ENTRIES));
	TRY(read_text_at(&answer, INFO_VERSION, info->version, sizeof info->version));
	TRY(read_bool_at(&answer, INFO_LOCKED, &info->is_locked));
	TRY(read_number_at(&answer, INFO_SIGNATURE_COUNT, &info->signature_count));
	TRY(read_number_at(&answer, INFO_COUNTER_COUNT, &info->counter_count));
	TRY(read_number_at(&answer, INFO_PCR_COUNT, &info->pcr_count));
	return answer.length == 0U ? CL_VAULT_OK : CL_VAULT_BAD_ANSWER;
}
