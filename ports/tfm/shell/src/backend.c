/*
 * backend.c - the server of the demo (backend.h).
 */
#include "backend.h"

#include <limits.h>
#include <string.h>

#include "psa/internal_trusted_storage.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		psa_status_t status_of_call = (call);                                                                  \
		if (status_of_call != PSA_SUCCESS) {                                                                   \
			return status_of_call;                                                                         \
		}                                                                                                      \
	} while (0)

#define P256_BITS        256U
#define COORDINATE_SIZE  32U
#define SIGNATURE_SIZE   (2U * COORDINATE_SIZE)
#define NUMBER_SIZE      4U
#define LABEL_SIZE       (sizeof CL_VAULT_COMMAND_LABEL - 1U)
#define SIGNED_HEAD_SIZE (LABEL_SIZE + CL_VAULT_POINT_SIZE + NUMBER_SIZE)

/* Where the last sequence number is in the storage. */
#define SEQUENCE_UID 1U

#define DER_SEQUENCE   0x30U
#define DER_INTEGER    0x02U
#define DER_HEAD_SIZE  2U
#define SIGN_BIT       0x80U
#define TOP_BYTE_SHIFT 24U

/* The private key of RFC 6979's test vectors for P-256 (A.2.5), so nobody can take it for a secret. */
static const uint8_t DEMO_KEY[COORDINATE_SIZE] = {
	0xC9, 0xAF, 0xA9, 0xD8, 0x45, 0xBA, 0x75, 0x16, 0x6B, 0x5C, 0x21, 0x57, 0x67, 0xB1, 0xD6, 0x93,
	0x4E, 0x50, 0xC3, 0xDB, 0x36, 0xE8, 0x9B, 0x12, 0x7B, 0x8A, 0x62, 0x2B, 0x12, 0x0F, 0x67, 0x21,
};

/* The demo key in TF-M's crypto service, imported at its first use. */
static psa_status_t get_key(psa_key_id_t *key)
{
	static psa_key_id_t imported = PSA_KEY_ID_NULL;

	if (imported == PSA_KEY_ID_NULL) {
		psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;

		psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
		psa_set_key_bits(&attributes, P256_BITS);
		psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_MESSAGE);
		psa_set_key_algorithm(&attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
		TRY(psa_import_key(&attributes, DEMO_KEY, sizeof DEMO_KEY, &imported));
	}
	*key = imported;
	return PSA_SUCCESS;
}

psa_status_t cl_backend_get_public_key(uint8_t point[CL_VAULT_POINT_SIZE])
{
	psa_key_id_t key;
	size_t length;

	TRY(get_key(&key));
	return psa_export_public_key(key, point, CL_VAULT_POINT_SIZE, &length);
}

/* Counts one up in the storage before the number is used, so that no number is used twice. */
static psa_status_t take_sequence(uint32_t *sequence)
{
	size_t length = 0;
	psa_status_t status = psa_its_get(SEQUENCE_UID, 0, sizeof *sequence, sequence, &length);

	if (status == PSA_ERROR_DOES_NOT_EXIST) {
		*sequence = 0;
	} else if (status != PSA_SUCCESS) {
		return status;
	}
	(*sequence)++;
	return psa_its_set(SEQUENCE_UID, sizeof *sequence, sequence, PSA_STORAGE_FLAG_NONE);
}

static void put_number(uint8_t bytes[NUMBER_SIZE], uint32_t value)
{
	for (uint32_t i = 0; i < NUMBER_SIZE; i++) {
		bytes[i] = (uint8_t)(value >> (TOP_BYTE_SHIFT - CHAR_BIT * i));
	}
}

/* Writes one half of a signature as a DER integer: no leading zeros, but one if the number would look negative. */
static size_t write_integer(const uint8_t number[COORDINATE_SIZE], uint8_t *der)
{
	size_t skipped = 0;
	size_t padding;
	size_t length;

	while (skipped < COORDINATE_SIZE - 1U && number[skipped] == 0U) {
		skipped++;
	}
	padding = (number[skipped] & SIGN_BIT) != 0U ? 1U : 0U;
	length = COORDINATE_SIZE - skipped;

	der[0] = DER_INTEGER;
	der[1] = (uint8_t)(padding + length);
	/* The padding, which the number overwrites if there is none. */
	der[DER_HEAD_SIZE] = 0;
	memcpy(&der[DER_HEAD_SIZE + padding], &number[skipped], length);
	return DER_HEAD_SIZE + padding + length;
}

psa_status_t cl_backend_sign(const uint8_t device[CL_VAULT_POINT_SIZE], const uint8_t *payload, size_t payload_length,
			     cl_backend_message *message)
{
	/* The label, the device's key, the sequence number, then the payload (examples/device-vault/README.md). */
	static uint8_t to_sign[SIGNED_HEAD_SIZE + CL_BACKEND_PAYLOAD_SIZE];
	uint8_t raw[SIGNATURE_SIZE];
	size_t raw_length = 0;
	size_t der_length = DER_HEAD_SIZE;
	psa_key_id_t key;

	if (payload_length > CL_BACKEND_PAYLOAD_SIZE) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	TRY(get_key(&key));
	TRY(take_sequence(&message->sequence));

	memcpy(to_sign, CL_VAULT_COMMAND_LABEL, LABEL_SIZE);
	memcpy(&to_sign[LABEL_SIZE], device, CL_VAULT_POINT_SIZE);
	put_number(&to_sign[LABEL_SIZE + CL_VAULT_POINT_SIZE], message->sequence);
	memcpy(&to_sign[SIGNED_HEAD_SIZE], payload, payload_length);
	TRY(psa_sign_message(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), to_sign, SIGNED_HEAD_SIZE + payload_length, raw,
			     sizeof raw, &raw_length));

	der_length += write_integer(raw, &message->signature[der_length]);
	der_length += write_integer(&raw[COORDINATE_SIZE], &message->signature[der_length]);
	message->signature[0] = DER_SEQUENCE;
	message->signature[1] = (uint8_t)(der_length - DER_HEAD_SIZE);
	message->signature_length = der_length;
	memcpy(message->payload, payload, payload_length);
	message->payload_length = payload_length;
	return PSA_SUCCESS;
}
