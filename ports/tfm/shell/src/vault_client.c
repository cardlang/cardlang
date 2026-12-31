/*
 * vault_client.c - the client of the device vault (vault_client.h). The messages are those of
 * examples/device-vault/README.md, and the calls those of cardlang_tfm.h.
 */
#include "vault_client.h"

#include <limits.h>
#include <string.h>

#include "psa/client.h"
#include "psa_manifest/sid.h"
#include "cardlang_tfm.h"
#include "vault_cbor.h"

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
#define REQUEST_COMMAND       3U
#define REQUEST_MAP           4U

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
	COMMAND_GET_INFO = 0x01,
	COMMAND_GET_PUBLIC_KEY = 0x02,
	COMMAND_MAKE_CSR = 0x03,
	COMMAND_SIGN = 0x04,
	COMMAND_ATTEST = 0x05,
	COMMAND_SEAL = 0x10,
	COMMAND_UNSEAL = 0x11,
	COMMAND_READ_COUNTER = 0x20,
	COMMAND_INCREMENT_COUNTER = 0x21,
	COMMAND_RAISE_COUNTER = 0x22,
	COMMAND_SET_BACKEND_KEY = 0x30,
	COMMAND_LOCK = 0x31,
	COMMAND_VERIFY_COMMAND = 0x32,
	COMMAND_READ_PCR = 0x40,
	COMMAND_EXTEND_PCR = 0x41
};

/* How many entries the maps have that have more than one. */
#define INFO_ENTRIES          5U
#define ATTEST_ANSWER_ENTRIES 2U
#define SEAL_ENTRIES          3U
#define RAISE_ENTRIES         2U
#define COMMAND_ENTRIES       3U
#define EXTEND_ENTRIES        2U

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
	if (vault->on_answer != NULL) {
		vault->on_answer(vault->on_answer_context);
	}
	return CL_VAULT_OK;
}

/* Starts a request to the vault. Without entries it is the command byte alone. */
static cl_cbor_writer begin_request(cl_vault *vault, uint8_t command, uint32_t entry_count)
{
	uint32_t capacity = (uint32_t)(sizeof vault->response - CARDLANG_TFM_HEADROOM);
	cl_cbor_writer writer = {&vault->request[REQUEST_MAP], sizeof vault->request - REQUEST_MAP, 0, false};

	vault->request[REQUEST_APPLET] = vault->applet;
	vault->request[REQUEST_CAPACITY_LOW] = (uint8_t)capacity;
	vault->request[REQUEST_CAPACITY_HIGH] = (uint8_t)(capacity >> CHAR_BIT);
	vault->request[REQUEST_COMMAND] = command;
	if (entry_count > 0U) {
		cl_cbor_write_map(&writer, entry_count);
	}
	return writer;
}

/* Sends a request, and reads the head of the answer: a map with this many entries, or nothing at all. */
static cl_vault_status send_request(cl_vault *vault, const cl_cbor_writer *request, uint32_t entry_count,
				    cl_cbor_reader *answer)
{
	size_t length = 0;

	if (request->is_full) {
		return CL_VAULT_TOO_LONG;
	}
	TRY(call_partition(vault, CARDLANG_TFM_COMMAND, (size_t)(request->next - vault->request), &length));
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

	answer->next = &vault->response[ENVELOPE_HEAD];
	answer->length = length - ENVELOPE_HEAD;
	answer->key = 0;
	return entry_count > 0U ? cl_cbor_read_map(answer, entry_count) : cl_cbor_read_end(answer);
}

/* Sends a request whose answer is one byte string. */
static cl_vault_status send_for_bytes(cl_vault *vault, const cl_cbor_writer *request, cl_vault_bytes *data)
{
	cl_cbor_reader answer;

	TRY(send_request(vault, request, 1, &answer));
	TRY(cl_cbor_read_bytes(&answer, data));
	return cl_cbor_read_end(&answer);
}

/* Sends a request whose answer is a byte string of a known length, and copies it. */
static cl_vault_status send_for_copy(cl_vault *vault, const cl_cbor_writer *request, uint8_t *copy, size_t length)
{
	cl_vault_bytes data;

	TRY(send_for_bytes(vault, request, &data));
	if (data.length != length) {
		return CL_VAULT_BAD_ANSWER;
	}
	memcpy(copy, data.data, length);
	return CL_VAULT_OK;
}

/* Sends a request whose answer is one number. */
static cl_vault_status send_for_number(cl_vault *vault, const cl_cbor_writer *request, uint32_t *value)
{
	cl_cbor_reader answer;

	TRY(send_request(vault, request, 1, &answer));
	TRY(cl_cbor_read_number(&answer, value));
	return cl_cbor_read_end(&answer);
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

const char *cl_vault_error_name(uint16_t error_code)
{
	static const char *const names[] = {
		[CL_VAULT_ERROR_MALFORMED] = "Malformed",
		[CL_VAULT_ERROR_UNSUPPORTED_COMMAND] = "UnsupportedCommand",
		[CL_VAULT_ERROR_NOT_PROVISIONED] = "NotProvisioned",
		[CL_VAULT_ERROR_LOCKED] = "Locked",
		[CL_VAULT_ERROR_NO_BACKEND_KEY] = "NoBackendKey",
		[CL_VAULT_ERROR_BAD_COUNTER] = "BadCounter",
		[CL_VAULT_ERROR_COUNTER_EXHAUSTED] = "CounterExhausted",
		[CL_VAULT_ERROR_NOT_HIGHER] = "NotHigher",
		[CL_VAULT_ERROR_BAD_BLOB] = "BadBlob",
		[CL_VAULT_ERROR_ROLLED_BACK] = "RolledBack",
		[CL_VAULT_ERROR_BAD_SIGNATURE] = "BadSignature",
		[CL_VAULT_ERROR_REPLAYED] = "Replayed",
		[CL_VAULT_ERROR_RESPONSE_TOO_SMALL] = "ResponseTooSmall",
		[CL_VAULT_ERROR_BAD_PCR] = "BadPcr",
		[CL_VAULT_ERROR_PCR_MISMATCH] = "PcrMismatch",
	};

	if (error_code >= sizeof names / sizeof names[0] || names[error_code] == NULL) {
		return "an unknown error";
	}
	return names[error_code];
}

cl_vault_status cl_vault_get_info(cl_vault *vault, cl_vault_info *info)
{
	cl_cbor_reader answer;
	cl_cbor_writer request = begin_request(vault, COMMAND_GET_INFO, 0);

	TRY(send_request(vault, &request, INFO_ENTRIES, &answer));
	TRY(cl_cbor_read_text(&answer, info->version, sizeof info->version));
	TRY(cl_cbor_read_bool(&answer, &info->is_locked));
	TRY(cl_cbor_read_number(&answer, &info->signature_count));
	TRY(cl_cbor_read_number(&answer, &info->counter_count));
	TRY(cl_cbor_read_number(&answer, &info->pcr_count));
	return cl_cbor_read_end(&answer);
}

cl_vault_status cl_vault_get_public_key(cl_vault *vault, uint8_t point[CL_VAULT_POINT_SIZE])
{
	cl_cbor_writer request = begin_request(vault, COMMAND_GET_PUBLIC_KEY, 0);

	return send_for_copy(vault, &request, point, CL_VAULT_POINT_SIZE);
}

cl_vault_status cl_vault_make_csr(cl_vault *vault, const char *common_name, cl_vault_bytes *csr)
{
	cl_cbor_writer request = begin_request(vault, COMMAND_MAKE_CSR, 1);

	cl_cbor_write_text(&request, common_name);
	return send_for_bytes(vault, &request, csr);
}

cl_vault_status cl_vault_set_backend_key(cl_vault *vault, const uint8_t point[CL_VAULT_POINT_SIZE])
{
	cl_cbor_reader answer;
	cl_cbor_writer request = begin_request(vault, COMMAND_SET_BACKEND_KEY, 1);

	cl_cbor_write_bytes(&request, point, CL_VAULT_POINT_SIZE);
	return send_request(vault, &request, 0, &answer);
}

cl_vault_status cl_vault_lock(cl_vault *vault)
{
	cl_cbor_reader answer;
	cl_cbor_writer request = begin_request(vault, COMMAND_LOCK, 0);

	return send_request(vault, &request, 0, &answer);
}

cl_vault_status cl_vault_sign(cl_vault *vault, const uint8_t digest[CL_VAULT_DIGEST_SIZE], cl_vault_bytes *signature)
{
	cl_cbor_writer request = begin_request(vault, COMMAND_SIGN, 1);

	cl_cbor_write_bytes(&request, digest, CL_VAULT_DIGEST_SIZE);
	return send_for_bytes(vault, &request, signature);
}

cl_vault_status cl_vault_attest(cl_vault *vault, const uint8_t *nonce, size_t nonce_length, cl_vault_bytes *signature,
				uint32_t *signature_count)
{
	cl_cbor_reader answer;
	cl_cbor_writer request = begin_request(vault, COMMAND_ATTEST, 1);

	cl_cbor_write_bytes(&request, nonce, nonce_length);
	TRY(send_request(vault, &request, ATTEST_ANSWER_ENTRIES, &answer));
	TRY(cl_cbor_read_bytes(&answer, signature));
	TRY(cl_cbor_read_number(&answer, signature_count));
	return cl_cbor_read_end(&answer);
}

cl_vault_status cl_vault_seal(cl_vault *vault, const uint8_t *data, size_t length, uint32_t counter, uint32_t pcrs,
			      cl_vault_bytes *blob)
{
	cl_cbor_writer request = begin_request(vault, COMMAND_SEAL, SEAL_ENTRIES);

	cl_cbor_write_bytes(&request, data, length);
	cl_cbor_write_number(&request, counter);
	cl_cbor_write_number(&request, pcrs);
	return send_for_bytes(vault, &request, blob);
}

cl_vault_status cl_vault_unseal(cl_vault *vault, const uint8_t *blob, size_t length, cl_vault_bytes *data)
{
	cl_cbor_writer request = begin_request(vault, COMMAND_UNSEAL, 1);

	cl_cbor_write_bytes(&request, blob, length);
	return send_for_bytes(vault, &request, data);
}

cl_vault_status cl_vault_read_counter(cl_vault *vault, uint32_t counter, uint32_t *value)
{
	cl_cbor_writer request = begin_request(vault, COMMAND_READ_COUNTER, 1);

	cl_cbor_write_number(&request, counter);
	return send_for_number(vault, &request, value);
}

cl_vault_status cl_vault_increment_counter(cl_vault *vault, uint32_t counter, uint32_t *value)
{
	cl_cbor_writer request = begin_request(vault, COMMAND_INCREMENT_COUNTER, 1);

	cl_cbor_write_number(&request, counter);
	return send_for_number(vault, &request, value);
}

cl_vault_status cl_vault_raise_counter(cl_vault *vault, uint32_t counter, uint32_t value)
{
	uint32_t new_value;
	cl_cbor_writer request = begin_request(vault, COMMAND_RAISE_COUNTER, RAISE_ENTRIES);

	cl_cbor_write_number(&request, counter);
	cl_cbor_write_number(&request, value);
	TRY(send_for_number(vault, &request, &new_value));
	return new_value == value ? CL_VAULT_OK : CL_VAULT_BAD_ANSWER;
}

cl_vault_status cl_vault_verify_command(cl_vault *vault, const cl_vault_command *command,
					uint8_t digest[CL_VAULT_DIGEST_SIZE])
{
	cl_cbor_writer request = begin_request(vault, COMMAND_VERIFY_COMMAND, COMMAND_ENTRIES);

	cl_cbor_write_bytes(&request, command->payload, command->payload_length);
	cl_cbor_write_number(&request, command->sequence);
	cl_cbor_write_bytes(&request, command->signature, command->signature_length);
	return send_for_copy(vault, &request, digest, CL_VAULT_DIGEST_SIZE);
}

cl_vault_status cl_vault_read_pcr(cl_vault *vault, uint32_t pcr, uint8_t value[CL_VAULT_DIGEST_SIZE])
{
	cl_cbor_writer request = begin_request(vault, COMMAND_READ_PCR, 1);

	cl_cbor_write_number(&request, pcr);
	return send_for_copy(vault, &request, value, CL_VAULT_DIGEST_SIZE);
}

cl_vault_status cl_vault_extend_pcr(cl_vault *vault, uint32_t pcr, const uint8_t measurement[CL_VAULT_DIGEST_SIZE],
				    uint8_t value[CL_VAULT_DIGEST_SIZE])
{
	cl_cbor_writer request = begin_request(vault, COMMAND_EXTEND_PCR, EXTEND_ENTRIES);

	cl_cbor_write_number(&request, pcr);
	cl_cbor_write_bytes(&request, measurement, CL_VAULT_DIGEST_SIZE);
	return send_for_copy(vault, &request, value, CL_VAULT_DIGEST_SIZE);
}
