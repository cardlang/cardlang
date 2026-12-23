/*
 * tfm_crypto.c - the TF-M HAL's inputs and results (HAL-11 to HAL-13), and its one-shot cryptography (HAL-25), through
 * TF-M's crypto service and the PSA Crypto API. Inputs go to the service in chunks, so their size isn't bounded by its
 * buffers.
 *
 * Every function computes its result into the HAL's own memory first, and checks the output's capacity last
 * (HAL-8, HAL-10, HAL-13).
 */
#include <string.h>

#include "tfm_internal.h"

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

cl_status cl_tfm_read_input(cl_hal *hal, const cl_in *input, unsigned slot, const uint8_t **bytes)
{
	if (input->ptr != NULL) {
		*bytes = input->ptr;
		return CL_OK;
	}
	if (input->len > sizeof hal->work->inputs[slot]) {
		return CL_ERR_CAPACITY;
	}
	if (input->len != 0) {
		TRY(input->read(input, 0, hal->work->inputs[slot], input->len));
	}
	*bytes = hal->work->inputs[slot];
	return CL_OK;
}

cl_status cl_tfm_feed(cl_hal *hal, const cl_in *input, uint32_t from, uint32_t length, cl_tfm_sink sink,
		      void *operation)
{
	for (uint32_t done = 0; done < length;) {
		uint32_t chunk_length = cl_tfm_minimum(length - done, CL_TFM_CHUNK);
		const uint8_t *bytes = hal->work->chunk;
		if (input->ptr != NULL) {
			bytes = input->ptr + from + done;
		} else {
			TRY(input->read(input, from + done, hal->work->chunk, chunk_length));
		}
		if (sink(operation, bytes, chunk_length) != PSA_SUCCESS) {
			return CL_FATAL;
		}
		done += chunk_length;
	}
	return CL_OK;
}

psa_status_t cl_tfm_hash_sink(void *operation, const uint8_t *bytes, size_t length)
{
	return psa_hash_update((psa_hash_operation_t *)operation, bytes, length);
}

psa_status_t cl_tfm_mac_sink(void *operation, const uint8_t *bytes, size_t length)
{
	return psa_mac_update((psa_mac_operation_t *)operation, bytes, length);
}

static psa_status_t associated_data_sink(void *operation, const uint8_t *bytes, size_t length)
{
	return psa_aead_update_ad((psa_aead_operation_t *)operation, bytes, length);
}

cl_status cl_tfm_write_result(const cl_out *output, const uint8_t *source, uint32_t length, uint32_t *written)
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

/* SHA-256 of an input. */
static cl_status hash_of(cl_hal *hal, const cl_in *input, uint8_t *hash)
{
	psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
	size_t length = 0;
	if (psa_hash_setup(&operation, PSA_ALG_SHA_256) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	cl_status status = cl_tfm_feed(hal, input, 0, input->len, cl_tfm_hash_sink, &operation);
	if (status == CL_OK &&
	    (psa_hash_finish(&operation, hash, SHA256_SIZE, &length) != PSA_SUCCESS || length != SHA256_SIZE)) {
		status = CL_FATAL;
	}
	/* The operation ends either way. */
	(void)psa_hash_abort(&operation);
	return status;
}

cl_status cl_hal_digest(cl_hal *hal, cl_digest_alg algorithm, const cl_in *data, const cl_out *output,
			uint32_t *written)
{
	(void)algorithm;
	TRY(hash_of(hal, data, hal->work->result));
	return cl_tfm_write_result(output, hal->work->result, SHA256_SIZE, written);
}

cl_status cl_hal_mac(cl_hal *hal, uint32_t key, cl_mac_alg algorithm, const cl_in *data, const cl_out *output,
		     uint32_t *written)
{
	(void)algorithm;
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	psa_mac_operation_t operation = PSA_MAC_OPERATION_INIT;
	size_t length = 0;
	if (psa_mac_sign_setup(&operation, found->backend_id, CL_TFM_HMAC) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	cl_status status = cl_tfm_feed(hal, data, 0, data->len, cl_tfm_mac_sink, &operation);
	if (status == CL_OK &&
	    (psa_mac_sign_finish(&operation, hal->work->result, SHA256_SIZE, &length) != PSA_SUCCESS ||
	     length != SHA256_SIZE)) {
		status = CL_FATAL;
	}
	/* The operation ends either way. */
	(void)psa_mac_abort(&operation);
	return status != CL_OK ? status : cl_tfm_write_result(output, hal->work->result, SHA256_SIZE, written);
}

static cl_status sign_hash(cl_hal *hal, const cl_tfm_key *key, const uint8_t *hash, uint32_t length,
			   const cl_out *output, uint32_t *written)
{
	size_t signature_length = 0;
	if (psa_sign_hash(key->backend_id, CL_TFM_ECDSA, hash, length, hal->work->result, ECDSA_SIGNATURE_SIZE,
			  &signature_length) != PSA_SUCCESS ||
	    signature_length != ECDSA_SIGNATURE_SIZE) {
		return CL_FATAL;
	}
	return cl_tfm_write_result(output, hal->work->result, ECDSA_SIGNATURE_SIZE, written);
}

cl_status cl_tfm_verify_hash(cl_hal *hal, const cl_tfm_key *key, const uint8_t *hash, uint32_t length,
			     const cl_in *signature, bool *valid)
{
	*valid = false;
	const uint8_t *signature_bytes;
	TRY(cl_tfm_read_input(hal, signature, SECOND_INPUT, &signature_bytes));
	if (signature->len != ECDSA_SIGNATURE_SIZE) {
		return CL_OK;
	}
	psa_status_t status =
		psa_verify_hash(key->backend_id, CL_TFM_ECDSA, hash, length, signature_bytes, ECDSA_SIGNATURE_SIZE);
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
	uint8_t hash[SHA256_SIZE];
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	TRY(hash_of(hal, message, hash));
	return sign_hash(hal, found, hash, SHA256_SIZE, output, written);
}

cl_status cl_hal_sign_digest(cl_hal *hal, uint32_t key, cl_sig_alg algorithm, const cl_in *digest, const cl_out *output,
			     uint32_t *written)
{
	(void)algorithm;
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *bytes;
	TRY(cl_tfm_read_input(hal, digest, FIRST_INPUT, &bytes));
	return sign_hash(hal, found, bytes, digest->len, output, written);
}

cl_status cl_hal_verify(cl_hal *hal, uint32_t key, cl_sig_alg algorithm, const cl_in *message, const cl_in *signature,
			bool *valid)
{
	(void)algorithm;
	uint8_t hash[SHA256_SIZE];
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	TRY(hash_of(hal, message, hash));
	return cl_tfm_verify_hash(hal, found, hash, SHA256_SIZE, signature, valid);
}

cl_status cl_hal_verify_digest(cl_hal *hal, uint32_t key, cl_sig_alg algorithm, const cl_in *digest,
			       const cl_in *signature, bool *valid)
{
	(void)algorithm;
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *bytes;
	TRY(cl_tfm_read_input(hal, digest, FIRST_INPUT, &bytes));
	return cl_tfm_verify_hash(hal, found, bytes, digest->len, signature, valid);
}

cl_status cl_hal_agree(cl_hal *hal, uint32_t key, const cl_in *peer, const cl_out *output, uint32_t *written)
{
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *point;
	TRY(cl_tfm_read_input(hal, peer, FIRST_INPUT, &point));
	if (peer->len != P256_POINT_SIZE || point[0] != UNCOMPRESSED_POINT) {
		return CL_ERR_MALFORMED;
	}
	size_t length = 0;
	psa_status_t status = psa_raw_key_agreement(PSA_ALG_ECDH, found->backend_id, point, P256_POINT_SIZE,
						    hal->work->result, ECDH_SECRET_SIZE, &length);
	if (status == PSA_ERROR_INVALID_ARGUMENT) {
		/* Not on the curve. */
		return CL_ERR_MALFORMED;
	}
	return status != PSA_SUCCESS || length != ECDH_SECRET_SIZE
		       ? CL_FATAL
		       : cl_tfm_write_result(output, hal->work->result, ECDH_SECRET_SIZE, written);
}

/* HKDF-SHA-256 of the inputs, into the HAL's memory. */
static psa_status_t run_hkdf(cl_hal *hal, const uint8_t *const inputs[CL_TFM_INPUTS], const cl_in *secret,
			     const cl_in *salt, const cl_in *info, uint32_t length)
{
	psa_key_derivation_operation_t operation = PSA_KEY_DERIVATION_OPERATION_INIT;
	psa_status_t status = psa_key_derivation_setup(&operation, PSA_ALG_HKDF(PSA_ALG_SHA_256));
	if (status == PSA_SUCCESS) {
		status = psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_SALT, inputs[SECOND_INPUT],
							salt->len);
	}
	if (status == PSA_SUCCESS) {
		status = psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_SECRET,
							inputs[FIRST_INPUT], secret->len);
	}
	if (status == PSA_SUCCESS) {
		status = psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_INFO, inputs[THIRD_INPUT],
							info->len);
	}
	for (uint32_t done = 0; status == PSA_SUCCESS && done < length; done += CL_TFM_CHUNK) {
		status = psa_key_derivation_output_bytes(&operation, hal->work->result + done,
							 cl_tfm_minimum(length - done, CL_TFM_CHUNK));
	}
	/* The operation ends either way. */
	(void)psa_key_derivation_abort(&operation);
	return status;
}

cl_status cl_hal_derive(cl_hal *hal, cl_kdf_alg algorithm, const cl_in *secret, const cl_in *salt, const cl_in *info,
			uint32_t length, const cl_out *output, uint32_t *written)
{
	(void)algorithm;
	const uint8_t *inputs[CL_TFM_INPUTS];
	TRY(cl_tfm_read_input(hal, secret, FIRST_INPUT, &inputs[FIRST_INPUT]));
	TRY(cl_tfm_read_input(hal, salt, SECOND_INPUT, &inputs[SECOND_INPUT]));
	TRY(cl_tfm_read_input(hal, info, THIRD_INPUT, &inputs[THIRD_INPUT]));
	if (length > HKDF_MAX_LENGTH) {
		return CL_ERR_MALFORMED;
	}
	if (length > output->cap || length > CL_TFM_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
	psa_status_t status = run_hkdf(hal, inputs, secret, salt, info, length);
	return status != PSA_SUCCESS ? CL_FATAL : cl_tfm_write_result(output, hal->work->result, length, written);
}

/* The bytes of an input from offset, a chunk of them in the HAL's memory if it's in persistent storage. */
static psa_status_t chunk_of(cl_hal *hal, const cl_in *input, uint32_t offset, uint32_t length, const uint8_t **bytes)
{
	if (input->ptr != NULL) {
		*bytes = input->ptr + offset;
		return PSA_SUCCESS;
	}
	*bytes = hal->work->chunk;
	return input->read(input, offset, hal->work->chunk, length) == CL_OK ? PSA_SUCCESS : PSA_ERROR_GENERIC_ERROR;
}

/* AES-CBC of an input with an IV, into the HAL's memory: how many bytes it wrote. */
static psa_status_t run_cipher(cl_hal *hal, const cl_tfm_key *key, cl_direction direction, const uint8_t *iv,
			       const cl_in *input, size_t *total)
{
	psa_cipher_operation_t operation = PSA_CIPHER_OPERATION_INIT;
	size_t length = 0;
	psa_status_t status = direction == CL_ENCRYPT
				      ? psa_cipher_encrypt_setup(&operation, key->backend_id, PSA_ALG_CBC_NO_PADDING)
				      : psa_cipher_decrypt_setup(&operation, key->backend_id, PSA_ALG_CBC_NO_PADDING);
	if (status == PSA_SUCCESS) {
		status = psa_cipher_set_iv(&operation, iv, AES_BLOCK_SIZE);
	}
	for (uint32_t done = 0; status == PSA_SUCCESS && done < input->len;) {
		uint32_t chunk_length = cl_tfm_minimum(input->len - done, CL_TFM_CHUNK);
		const uint8_t *bytes;
		status = chunk_of(hal, input, done, chunk_length, &bytes);
		if (status == PSA_SUCCESS) {
			status = psa_cipher_update(&operation, bytes, chunk_length, hal->work->result + *total,
						   CL_TFM_SCRATCH - *total, &length);
		}
		*total += length;
		done += chunk_length;
	}
	if (status == PSA_SUCCESS) {
		status = psa_cipher_finish(&operation, hal->work->result + *total, CL_TFM_SCRATCH - *total, &length);
		*total += length;
	}
	/* The operation ends either way. */
	(void)psa_cipher_abort(&operation);
	return status;
}

cl_status cl_hal_cipher(cl_hal *hal, uint32_t key, cl_cipher_alg algorithm, cl_direction direction, const cl_in *iv,
			const cl_in *input, const cl_out *output, uint32_t *written)
{
	(void)algorithm;
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	const uint8_t *iv_bytes;
	TRY(cl_tfm_read_input(hal, iv, FIRST_INPUT, &iv_bytes));
	if (iv->len != AES_BLOCK_SIZE || input->len % AES_BLOCK_SIZE != 0) {
		return CL_ERR_MALFORMED;
	}
	if (input->len > CL_TFM_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
	size_t total = 0;
	psa_status_t status = run_cipher(hal, found, direction, iv_bytes, input, &total);
	if (status != PSA_SUCCESS || total != input->len) {
		return CL_FATAL;
	}
	return cl_tfm_write_result(output, hal->work->result, input->len, written);
}

/* The ciphertext or plaintext of an AEAD operation, body bytes of input, into the HAL's memory. */
static psa_status_t aead_body(cl_hal *hal, psa_aead_operation_t *operation, const cl_in *input, uint32_t body,
			      size_t *total)
{
	psa_status_t status = PSA_SUCCESS;
	size_t length = 0;
	for (uint32_t done = 0; status == PSA_SUCCESS && done < body;) {
		uint32_t chunk_length = cl_tfm_minimum(body - done, CL_TFM_CHUNK);
		const uint8_t *bytes;
		status = chunk_of(hal, input, done, chunk_length, &bytes);
		if (status == PSA_SUCCESS) {
			status = psa_aead_update(operation, bytes, chunk_length, hal->work->result + *total,
						 CL_TFM_SCRATCH - *total, &length);
		}
		*total += length;
		done += chunk_length;
	}
	return status;
}

/* The end of an AEAD operation: the tag after the ciphertext, or the check of the tag. */
static psa_status_t aead_finish(cl_hal *hal, psa_aead_operation_t *operation, cl_direction direction, uint32_t body,
				const uint8_t tag[GCM_TAG_SIZE], size_t *total)
{
	size_t length = 0;
	if (direction == CL_DECRYPT) {
		psa_status_t status = psa_aead_verify(operation, hal->work->result + *total, CL_TFM_SCRATCH - *total,
						      &length, tag, GCM_TAG_SIZE);
		*total += length;
		return status;
	}
	size_t tag_length = 0;
	psa_status_t status = psa_aead_finish(operation, hal->work->result + *total, CL_TFM_SCRATCH - *total, &length,
					      hal->work->result + body, GCM_TAG_SIZE, &tag_length);
	*total += length;
	if (status == PSA_SUCCESS && tag_length != GCM_TAG_SIZE) {
		status = PSA_ERROR_GENERIC_ERROR;
	}
	*total += tag_length;
	return status;
}

/* AES-GCM of an input with a nonce and associated data, into the HAL's memory: how many bytes it wrote. */
static psa_status_t run_aead(cl_hal *hal, const cl_tfm_key *key, cl_direction direction, const uint8_t *nonce,
			     const cl_in *aad, const cl_in *input, const uint8_t tag[GCM_TAG_SIZE], size_t *total)
{
	uint32_t body = direction == CL_ENCRYPT ? input->len : input->len - GCM_TAG_SIZE;
	psa_aead_operation_t operation = PSA_AEAD_OPERATION_INIT;
	psa_status_t status = direction == CL_ENCRYPT
				      ? psa_aead_encrypt_setup(&operation, key->backend_id, PSA_ALG_GCM)
				      : psa_aead_decrypt_setup(&operation, key->backend_id, PSA_ALG_GCM);
	if (status == PSA_SUCCESS) {
		status = psa_aead_set_nonce(&operation, nonce, GCM_NONCE_SIZE);
	}
	if (status == PSA_SUCCESS && cl_tfm_feed(hal, aad, 0, aad->len, associated_data_sink, &operation) != CL_OK) {
		status = PSA_ERROR_GENERIC_ERROR;
	}
	if (status == PSA_SUCCESS) {
		status = aead_body(hal, &operation, input, body, total);
	}
	if (status == PSA_SUCCESS) {
		status = aead_finish(hal, &operation, direction, body, tag, total);
	}
	/* The operation ends either way. */
	(void)psa_aead_abort(&operation);
	return status;
}

/* NOLINTNEXTLINE(readability-function-size): cl_hal.h gives it 9 parameters, the HAL's largest call. */
cl_status cl_hal_aead(cl_hal *hal, uint32_t key, cl_aead_alg algorithm, cl_direction direction, const cl_in *nonce,
		      const cl_in *aad, const cl_in *input, const cl_out *output, uint32_t *written)
{
	(void)algorithm;
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (nonce->len != GCM_NONCE_SIZE || (direction == CL_DECRYPT && input->len < GCM_TAG_SIZE)) {
		return CL_ERR_MALFORMED;
	}
	uint32_t result_length = direction == CL_ENCRYPT ? input->len + GCM_TAG_SIZE : input->len - GCM_TAG_SIZE;
	if (result_length > output->cap || result_length > CL_TFM_SCRATCH) {
		/* Before the tag is checked (BP-8). */
		return CL_ERR_CAPACITY;
	}
	const uint8_t *nonce_bytes;
	TRY(cl_tfm_read_input(hal, nonce, FIRST_INPUT, &nonce_bytes));
	uint8_t tag[GCM_TAG_SIZE];
	if (direction == CL_DECRYPT && input->ptr != NULL) {
		/* The tag follows the ciphertext. */
		memcpy(tag, input->ptr + result_length, GCM_TAG_SIZE);
	} else if (direction == CL_DECRYPT) {
		TRY(input->read(input, result_length, tag, GCM_TAG_SIZE));
	}
	size_t total = 0;
	psa_status_t status = run_aead(hal, found, direction, nonce_bytes, aad, input, tag, &total);
	if (status == PSA_ERROR_INVALID_SIGNATURE) {
		/* Nothing is written (HAL-8). */
		return CL_ERR_AUTH_FAILED;
	}
	if (status != PSA_SUCCESS || total != result_length) {
		return CL_FATAL;
	}
	return cl_tfm_write_result(output, hal->work->result, result_length, written);
}
