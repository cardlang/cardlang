/*
 * host_crypto.c - the host HAL's inputs and results (HAL-11 to HAL-13), and its one-shot cryptography (HAL-25), through
 * Mbed TLS: PSA Crypto for hashes, HMAC, deterministic ECDSA (RFC 6979, as the Python VM), ECDH, AES-CBC and AES-GCM,
 * and mbedtls_hkdf for HKDF.
 *
 * Every function computes its result into the HAL's own memory first, and checks the output's capacity last
 * (HAL-8, HAL-10, HAL-13).
 */
#include <string.h>

#include "host_internal.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"

#define SHA256_SIZE          32u
#define ECDSA_SIGNATURE_SIZE 64u
#define P256_POINT_SIZE      65u
#define ECDH_SECRET_SIZE     32u
#define AES_BLOCK_SIZE       16u
#define GCM_NONCE_SIZE       12u
#define GCM_TAG_SIZE         16u
#define HKDF_MAX_LENGTH      (255u * SHA256_SIZE)
/* An uncompressed point starts with this byte. */
#define UNCOMPRESSED_POINT   0x04u

/* The slots of the HAL's memory for inputs read whole: one for each input of a call. */
enum {
	FIRST_INPUT = 0,
	SECOND_INPUT = 1,
	THIRD_INPUT = 2
};

cl_status cl_host_read_input(cl_hal *hal, const cl_in *input, unsigned slot, const uint8_t **bytes)
{
	if (input->ptr != NULL) {
		*bytes = input->ptr;
		return CL_OK;
	}
	if (input->len > CL_HOST_PARTITION) {
		return CL_FATAL;
	}
	if (input->len != 0) {
		TRY(input->read(input, 0, hal->inputs[slot], input->len));
	}
	*bytes = hal->inputs[slot];
	return CL_OK;
}

cl_status cl_host_write_result(const cl_out *output, const uint8_t *source, uint32_t length, uint32_t *written)
{
	if (length > output->cap) {
		return CL_ERR_CAPACITY;
	}
	if (output->ptr != NULL) {
		memmove(output->ptr, source, length);
	} else if (length != 0) {
		TRY(output->write(output, 0, source, length));
	}
	if (written != NULL) {
		*written = length;
	}
	return CL_OK;
}

cl_status cl_hal_digest(cl_hal *hal, cl_digest_alg algorithm, const cl_in *data, const cl_out *output,
			uint32_t *written)
{
	(void)algorithm;
	const uint8_t *bytes;
	TRY(cl_host_read_input(hal, data, FIRST_INPUT, &bytes));
	size_t length = 0;
	if (psa_hash_compute(PSA_ALG_SHA_256, bytes, data->len, hal->result, SHA256_SIZE, &length) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	return cl_host_write_result(output, hal->result, SHA256_SIZE, written);
}

cl_status cl_hal_mac(cl_hal *hal, uint32_t key, cl_mac_alg algorithm, const cl_in *data, const cl_out *output,
		     uint32_t *written)
{
	(void)algorithm;
	const cl_host_key *found = cl_host_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *bytes;
	TRY(cl_host_read_input(hal, data, FIRST_INPUT, &bytes));
	psa_key_id_t id;
	size_t length = 0;
	if (cl_host_import_key(found->type, found->material, found->material_length, CL_HOST_HMAC,
			       PSA_KEY_USAGE_SIGN_MESSAGE, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status = psa_mac_compute(id, CL_HOST_HMAC, bytes, data->len, hal->result, SHA256_SIZE, &length);
	/* A key for one use. */
	(void)psa_destroy_key(id);
	return status != PSA_SUCCESS ? CL_FATAL : cl_host_write_result(output, hal->result, SHA256_SIZE, written);
}

/* cl_hal_sign, or cl_hal_sign_digest when hashed. */
static cl_status sign(cl_hal *hal, uint32_t key, bool hashed, const cl_in *input, const cl_out *output,
		      uint32_t *written)
{
	const cl_host_key *found = cl_host_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *bytes;
	TRY(cl_host_read_input(hal, input, FIRST_INPUT, &bytes));
	psa_key_id_t id;
	size_t length = 0;
	psa_status_t status;
	if (cl_host_import_key(found->type, found->material, found->material_length, CL_HOST_ECDSA,
			       hashed ? PSA_KEY_USAGE_SIGN_HASH : PSA_KEY_USAGE_SIGN_MESSAGE, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	if (hashed) {
		status =
			psa_sign_hash(id, CL_HOST_ECDSA, bytes, input->len, hal->result, ECDSA_SIGNATURE_SIZE, &length);
	} else {
		status = psa_sign_message(id, CL_HOST_ECDSA, bytes, input->len, hal->result, ECDSA_SIGNATURE_SIZE,
					  &length);
	}
	/* A key for one use. */
	(void)psa_destroy_key(id);
	return status != PSA_SUCCESS || length != ECDSA_SIGNATURE_SIZE
		       ? CL_FATAL
		       : cl_host_write_result(output, hal->result, ECDSA_SIGNATURE_SIZE, written);
}

cl_status cl_host_verify(cl_hal *hal, const cl_host_key *key, bool hashed, const uint8_t *data, uint32_t length,
			 const cl_in *signature, bool *valid)
{
	*valid = false;
	const uint8_t *signature_bytes;
	TRY(cl_host_read_input(hal, signature, SECOND_INPUT, &signature_bytes));
	if (signature->len != ECDSA_SIGNATURE_SIZE) {
		return CL_OK;
	}
	psa_key_id_t id;
	if (cl_host_import_key(key->type, key->material, key->material_length, CL_HOST_ECDSA,
			       hashed ? PSA_KEY_USAGE_VERIFY_HASH : PSA_KEY_USAGE_VERIFY_MESSAGE, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status;
	if (hashed) {
		status = psa_verify_hash(id, CL_HOST_ECDSA, data, length, signature_bytes, ECDSA_SIGNATURE_SIZE);
	} else {
		status = psa_verify_message(id, CL_HOST_ECDSA, data, length, signature_bytes, ECDSA_SIGNATURE_SIZE);
	}
	/* A key for one use. */
	(void)psa_destroy_key(id);
	if (status == PSA_SUCCESS) {
		*valid = true;
		return CL_OK;
	}
	return (status == PSA_ERROR_INVALID_SIGNATURE || status == PSA_ERROR_INVALID_ARGUMENT) ? CL_OK : CL_FATAL;
}

cl_status cl_hal_sign(cl_hal *hal, uint32_t key, cl_sig_alg algorithm, const cl_in *message, const cl_out *output,
		      uint32_t *written)
{
	(void)algorithm;
	return sign(hal, key, false, message, output, written);
}

cl_status cl_hal_sign_digest(cl_hal *hal, uint32_t key, cl_sig_alg algorithm, const cl_in *digest, const cl_out *output,
			     uint32_t *written)
{
	(void)algorithm;
	return sign(hal, key, true, digest, output, written);
}

cl_status cl_hal_verify(cl_hal *hal, uint32_t key, cl_sig_alg algorithm, const cl_in *message, const cl_in *signature,
			bool *valid)
{
	(void)algorithm;
	const cl_host_key *found = cl_host_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *bytes;
	TRY(cl_host_read_input(hal, message, FIRST_INPUT, &bytes));
	return cl_host_verify(hal, found, false, bytes, message->len, signature, valid);
}

cl_status cl_hal_verify_digest(cl_hal *hal, uint32_t key, cl_sig_alg algorithm, const cl_in *digest,
			       const cl_in *signature, bool *valid)
{
	(void)algorithm;
	const cl_host_key *found = cl_host_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *bytes;
	TRY(cl_host_read_input(hal, digest, FIRST_INPUT, &bytes));
	return cl_host_verify(hal, found, true, bytes, digest->len, signature, valid);
}

cl_status cl_hal_agree(cl_hal *hal, uint32_t key, const cl_in *peer, const cl_out *output, uint32_t *written)
{
	const cl_host_key *found = cl_host_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *point;
	TRY(cl_host_read_input(hal, peer, FIRST_INPUT, &point));
	if (peer->len != P256_POINT_SIZE || point[0] != UNCOMPRESSED_POINT) {
		return CL_ERR_MALFORMED;
	}
	psa_key_id_t id;
	size_t length = 0;
	if (cl_host_import_key(found->type, found->material, found->material_length, PSA_ALG_ECDH, PSA_KEY_USAGE_DERIVE,
			       &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status =
		psa_raw_key_agreement(PSA_ALG_ECDH, id, point, P256_POINT_SIZE, hal->result, ECDH_SECRET_SIZE, &length);
	/* A key for one use. */
	(void)psa_destroy_key(id);
	if (status == PSA_ERROR_INVALID_ARGUMENT) {
		/* Not on the curve. */
		return CL_ERR_MALFORMED;
	}
	return status != PSA_SUCCESS || length != ECDH_SECRET_SIZE
		       ? CL_FATAL
		       : cl_host_write_result(output, hal->result, ECDH_SECRET_SIZE, written);
}

cl_status cl_hal_derive(cl_hal *hal, cl_kdf_alg algorithm, const cl_in *secret, const cl_in *salt, const cl_in *info,
			uint32_t length, const cl_out *output, uint32_t *written)
{
	(void)algorithm;
	const uint8_t *secret_bytes;
	const uint8_t *salt_bytes;
	const uint8_t *info_bytes;
	TRY(cl_host_read_input(hal, secret, FIRST_INPUT, &secret_bytes));
	TRY(cl_host_read_input(hal, salt, SECOND_INPUT, &salt_bytes));
	TRY(cl_host_read_input(hal, info, THIRD_INPUT, &info_bytes));
	if (length > HKDF_MAX_LENGTH) {
		return CL_ERR_MALFORMED;
	}
	if (mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), salt_bytes, salt->len, secret_bytes, secret->len,
			 info_bytes, info->len, hal->result, length) != 0) {
		return CL_FATAL;
	}
	return cl_host_write_result(output, hal->result, length, written);
}

/* AES-CBC with a PSA key, of input with an IV, into the HAL's memory: how many bytes it wrote. */
static psa_status_t run_cipher(cl_hal *hal, psa_key_id_t id, cl_direction direction, const uint8_t *iv,
			       const uint8_t *input, uint32_t length, size_t *written)
{
	size_t updated = 0;
	size_t finished = 0;
	psa_cipher_operation_t operation = PSA_CIPHER_OPERATION_INIT;
	psa_status_t status = direction == CL_ENCRYPT
				      ? psa_cipher_encrypt_setup(&operation, id, PSA_ALG_CBC_NO_PADDING)
				      : psa_cipher_decrypt_setup(&operation, id, PSA_ALG_CBC_NO_PADDING);
	if (status == PSA_SUCCESS) {
		status = psa_cipher_set_iv(&operation, iv, AES_BLOCK_SIZE);
	}
	if (status == PSA_SUCCESS) {
		status = psa_cipher_update(&operation, input, length, hal->result, CL_HOST_SCRATCH, &updated);
	}
	if (status == PSA_SUCCESS) {
		status = psa_cipher_finish(&operation, hal->result + updated, CL_HOST_SCRATCH - updated, &finished);
	}
	/* The operation ends either way. */
	(void)psa_cipher_abort(&operation);
	*written = updated + finished;
	return status;
}

cl_status cl_hal_cipher(cl_hal *hal, uint32_t key, cl_cipher_alg algorithm, cl_direction direction, const cl_in *iv,
			const cl_in *input, const cl_out *output, uint32_t *written)
{
	(void)algorithm;
	const cl_host_key *found = cl_host_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *iv_bytes;
	const uint8_t *bytes;
	TRY(cl_host_read_input(hal, iv, FIRST_INPUT, &iv_bytes));
	TRY(cl_host_read_input(hal, input, SECOND_INPUT, &bytes));
	if (iv->len != AES_BLOCK_SIZE || input->len % AES_BLOCK_SIZE != 0) {
		return CL_ERR_MALFORMED;
	}
	if (input->len > CL_HOST_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
	psa_key_id_t id;
	if (cl_host_import_key(found->type, found->material, found->material_length, PSA_ALG_CBC_NO_PADDING,
			       PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	size_t length = 0;
	psa_status_t status = run_cipher(hal, id, direction, iv_bytes, bytes, input->len, &length);
	/* A key for one use. */
	(void)psa_destroy_key(id);
	if (status != PSA_SUCCESS || length != input->len) {
		return CL_FATAL;
	}
	return cl_host_write_result(output, hal->result, input->len, written);
}

/* AES-GCM of a call's inputs with a key, into the HAL's memory: how many bytes it wrote. */
static cl_status run_aead(cl_hal *hal, const cl_host_key *key, cl_direction direction,
			  const uint8_t *const inputs[CL_HOST_INPUTS], const cl_in *aad, const cl_in *input,
			  size_t *length)
{
	psa_key_id_t id;
	if (cl_host_import_key(key->type, key->material, key->material_length, PSA_ALG_GCM,
			       PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	const uint8_t *nonce = inputs[FIRST_INPUT];
	const uint8_t *associated = inputs[SECOND_INPUT];
	const uint8_t *text = inputs[THIRD_INPUT];
	psa_status_t status;
	if (direction == CL_ENCRYPT) {
		status = psa_aead_encrypt(id, PSA_ALG_GCM, nonce, GCM_NONCE_SIZE, associated, aad->len, text,
					  input->len, hal->result, CL_HOST_SCRATCH, length);
	} else {
		status = psa_aead_decrypt(id, PSA_ALG_GCM, nonce, GCM_NONCE_SIZE, associated, aad->len, text,
					  input->len, hal->result, CL_HOST_SCRATCH, length);
	}
	/* A key for one use. */
	(void)psa_destroy_key(id);
	if (status == PSA_ERROR_INVALID_SIGNATURE) {
		/* Nothing is written (HAL-8). */
		return CL_ERR_AUTH_FAILED;
	}
	return status == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

/* NOLINTNEXTLINE(readability-function-size): cl_hal.h gives it 9 parameters, the HAL's largest call. */
cl_status cl_hal_aead(cl_hal *hal, uint32_t key, cl_aead_alg algorithm, cl_direction direction, const cl_in *nonce,
		      const cl_in *aad, const cl_in *input, const cl_out *output, uint32_t *written)
{
	(void)algorithm;
	const cl_host_key *found = cl_host_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (nonce->len != GCM_NONCE_SIZE || (direction == CL_DECRYPT && input->len < GCM_TAG_SIZE)) {
		return CL_ERR_MALFORMED;
	}
	uint32_t result_length = direction == CL_ENCRYPT ? input->len + GCM_TAG_SIZE : input->len - GCM_TAG_SIZE;
	if (result_length > output->cap || result_length > CL_HOST_SCRATCH) {
		/* Before the tag is checked (BP-8). */
		return CL_ERR_CAPACITY;
	}
	const uint8_t *inputs[CL_HOST_INPUTS];
	TRY(cl_host_read_input(hal, nonce, FIRST_INPUT, &inputs[FIRST_INPUT]));
	TRY(cl_host_read_input(hal, aad, SECOND_INPUT, &inputs[SECOND_INPUT]));
	TRY(cl_host_read_input(hal, input, THIRD_INPUT, &inputs[THIRD_INPUT]));
	size_t length = 0;
	TRY(run_aead(hal, found, direction, inputs, aad, input, &length));
	if (length != result_length) {
		return CL_FATAL;
	}
	return cl_host_write_result(output, hal->result, result_length, written);
}
