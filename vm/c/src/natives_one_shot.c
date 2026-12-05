/*
 * natives_one_shot.c - one-shot cryptography (BP-29): the checks of the profile in the order of BP-8, then the HAL's
 * call, with the views as descriptors.
 */
#include "identifiers.h"
#include "native_catalog.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

/* The sizes of the algorithms' results and parameters, in bytes (BP-29). */
#define SHA256_SIZE          32U
#define ECDSA_SIGNATURE_SIZE 64U /* r and s */
#define ECDH_SECRET_SIZE     32U
#define HKDF_MAX_LENGTH      8160U /* 255 blocks of SHA-256 (RFC 5869) */
#define AES_BLOCK_SIZE       16U
#define GCM_NONCE_SIZE       12U
#define GCM_TAG_SIZE         16U

static int compute_digest(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	cl_digest_alg algorithm = (cl_digest_alg)cl_take_scalar(arguments);
	cl_input_view message;
	cl_output_view digest;
	message.view = cl_take_view(arguments);
	digest.view = cl_take_view(arguments);

	TRY(cl_open_input(vm, &message));
	TRY(cl_open_output(vm, SHA256_SIZE, &digest));
	cl_status status = cl_hal_digest(vm->hal, algorithm, &message.descriptor, &digest.descriptor, result);
	return cl_close_output(vm, &digest, status);
}

static int compute_mac(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t key = cl_take_scalar(arguments);
	cl_mac_alg algorithm = (cl_mac_alg)cl_take_scalar(arguments);
	cl_input_view message;
	cl_output_view mac;
	message.view = cl_take_view(arguments);
	mac.view = cl_take_view(arguments);

	TRY(cl_require_key(vm, key, CL_KEY_TYPES_HMAC, NULL));
	TRY(cl_open_input(vm, &message));
	TRY(cl_open_output(vm, SHA256_SIZE, &mac));
	cl_status status = cl_hal_mac(vm->hal, key, algorithm, &message.descriptor, &mac.descriptor, result);
	return cl_close_output(vm, &mac, status);
}

/* card.crypto.sign, or card.crypto.sign_digest, which needs a digest of the right size. */
static int sign(cl_vm *vm, cl_arguments *arguments, uint32_t *result, bool is_digest)
{
	uint32_t key = cl_take_scalar(arguments);
	cl_sig_alg algorithm = (cl_sig_alg)cl_take_scalar(arguments);
	cl_input_view message;
	cl_output_view signature;
	message.view = cl_take_view(arguments);
	signature.view = cl_take_view(arguments);

	TRY(cl_require_key(vm, key, CL_KEY_TYPES_EC_PRIVATE, NULL));
	if (is_digest && message.view.length != SHA256_SIZE) {
		return cl_error(CL_ERR_MALFORMED);
	}
	TRY(cl_open_input(vm, &message));
	TRY(cl_open_output(vm, ECDSA_SIGNATURE_SIZE, &signature));
	cl_status status;
	if (is_digest) {
		status =
			cl_hal_sign_digest(vm->hal, key, algorithm, &message.descriptor, &signature.descriptor, result);
	} else {
		status = cl_hal_sign(vm->hal, key, algorithm, &message.descriptor, &signature.descriptor, result);
	}
	return cl_close_output(vm, &signature, status);
}

/* card.crypto.verify, or card.crypto.verify_digest, which needs a digest of the right size. */
static int verify(cl_vm *vm, cl_arguments *arguments, uint32_t *result, bool is_digest)
{
	uint32_t key = cl_take_scalar(arguments);
	cl_sig_alg algorithm = (cl_sig_alg)cl_take_scalar(arguments);
	cl_input_view message;
	cl_input_view signature;
	message.view = cl_take_view(arguments);
	signature.view = cl_take_view(arguments);

	TRY(cl_require_key(vm, key, CL_KEY_TYPES_EC, NULL));
	if (is_digest && message.view.length != SHA256_SIZE) {
		return cl_error(CL_ERR_MALFORMED);
	}
	TRY(cl_open_input(vm, &message));
	TRY(cl_open_input(vm, &signature));
	bool valid = false;
	cl_status status;
	if (is_digest) {
		status = cl_hal_verify_digest(vm->hal, key, algorithm, &message.descriptor, &signature.descriptor,
					      &valid);
	} else {
		status = cl_hal_verify(vm->hal, key, algorithm, &message.descriptor, &signature.descriptor, &valid);
	}
	TRY(cl_status_result(status));
	*result = valid;
	return 0;
}

static int agree(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	uint32_t key = cl_take_scalar(arguments);
	cl_input_view public_point;
	cl_output_view secret;
	public_point.view = cl_take_view(arguments);
	secret.view = cl_take_view(arguments);

	TRY(cl_require_key(vm, key, CL_KEY_TYPES_EC_PRIVATE, NULL));
	TRY(cl_open_input(vm, &public_point));
	TRY(cl_open_output(vm, ECDH_SECRET_SIZE, &secret));
	cl_status status = cl_hal_agree(vm->hal, key, &public_point.descriptor, &secret.descriptor, result);
	return cl_close_output(vm, &secret, status);
}

static int derive(cl_vm *vm, cl_arguments *arguments, uint32_t *result)
{
	cl_kdf_alg algorithm = (cl_kdf_alg)cl_take_scalar(arguments);
	cl_input_view secret;
	cl_input_view salt;
	cl_input_view info;
	cl_output_view derived;
	secret.view = cl_take_view(arguments);
	salt.view = cl_take_view(arguments);
	info.view = cl_take_view(arguments);
	uint32_t length = cl_take_scalar(arguments);
	derived.view = cl_take_view(arguments);

	if (length < 1 || length > HKDF_MAX_LENGTH) {
		return cl_error(CL_ERR_MALFORMED);
	}
	TRY(cl_open_input(vm, &secret));
	TRY(cl_open_input(vm, &salt));
	TRY(cl_open_input(vm, &info));
	TRY(cl_open_output(vm, length, &derived));
	cl_status status = cl_hal_derive(vm->hal, algorithm, &secret.descriptor, &salt.descriptor, &info.descriptor,
					 length, &derived.descriptor, result);
	return cl_close_output(vm, &derived, status);
}

/* card.crypto.encrypt or card.crypto.decrypt, with AES-CBC. */
static int run_cipher(cl_vm *vm, cl_arguments *arguments, uint32_t *result, cl_direction direction)
{
	uint32_t key = cl_take_scalar(arguments);
	cl_cipher_alg algorithm = (cl_cipher_alg)cl_take_scalar(arguments);
	cl_input_view iv;
	cl_input_view text;
	cl_output_view processed;
	iv.view = cl_take_view(arguments);
	text.view = cl_take_view(arguments);
	processed.view = cl_take_view(arguments);

	TRY(cl_require_key(vm, key, CL_KEY_TYPES_AES, NULL));
	if (iv.view.length != AES_BLOCK_SIZE || text.view.length % AES_BLOCK_SIZE != 0) {
		return cl_error(CL_ERR_MALFORMED);
	}
	TRY(cl_open_input(vm, &iv));
	TRY(cl_open_input(vm, &text));
	TRY(cl_open_output(vm, text.view.length, &processed));
	cl_status status = cl_hal_cipher(vm->hal, key, algorithm, direction, &iv.descriptor, &text.descriptor,
					 &processed.descriptor, result);
	return cl_close_output(vm, &processed, status);
}

/* card.crypto.encrypt_aead or card.crypto.decrypt_aead, with AES-GCM. The tag follows the ciphertext. */
static int run_aead(cl_vm *vm, cl_arguments *arguments, uint32_t *result, cl_direction direction)
{
	uint32_t key = cl_take_scalar(arguments);
	cl_aead_alg algorithm = (cl_aead_alg)cl_take_scalar(arguments);
	cl_input_view nonce;
	cl_input_view associated;
	cl_input_view text;
	cl_output_view processed;
	nonce.view = cl_take_view(arguments);
	associated.view = cl_take_view(arguments);
	text.view = cl_take_view(arguments);
	processed.view = cl_take_view(arguments);

	TRY(cl_require_key(vm, key, CL_KEY_TYPES_AES, NULL));
	/* The output's capacity comes before the tag (BP-8). */
	if (nonce.view.length != GCM_NONCE_SIZE || (direction == CL_DECRYPT && text.view.length < GCM_TAG_SIZE)) {
		return cl_error(CL_ERR_MALFORMED);
	}
	TRY(cl_open_input(vm, &nonce));
	TRY(cl_open_input(vm, &associated));
	TRY(cl_open_input(vm, &text));
	uint32_t expected = direction == CL_ENCRYPT ? text.view.length + GCM_TAG_SIZE : text.view.length - GCM_TAG_SIZE;
	TRY(cl_open_output(vm, expected, &processed));
	cl_status status = cl_hal_aead(vm->hal, key, algorithm, direction, &nonce.descriptor, &associated.descriptor,
				       &text.descriptor, &processed.descriptor, result);
	return cl_close_output(vm, &processed, status);
}

int cl_natives_one_shot(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result)
{
	cl_arguments arguments = {cells, 0};
	switch (number) {
	case CL_NATIVE_DIGEST:
		return compute_digest(vm, &arguments, result);
	case CL_NATIVE_MAC:
		return compute_mac(vm, &arguments, result);
	case CL_NATIVE_SIGN:
	case CL_NATIVE_SIGN_DIGEST:
		return sign(vm, &arguments, result, number == CL_NATIVE_SIGN_DIGEST);
	case CL_NATIVE_VERIFY:
	case CL_NATIVE_VERIFY_DIGEST:
		return verify(vm, &arguments, result, number == CL_NATIVE_VERIFY_DIGEST);
	case CL_NATIVE_AGREE:
		return agree(vm, &arguments, result);
	case CL_NATIVE_DERIVE:
		return derive(vm, &arguments, result);
	case CL_NATIVE_ENCRYPT:
	case CL_NATIVE_DECRYPT:
		return run_cipher(vm, &arguments, result, number == CL_NATIVE_ENCRYPT ? CL_ENCRYPT : CL_DECRYPT);
	case CL_NATIVE_ENCRYPT_AEAD:
	case CL_NATIVE_DECRYPT_AEAD:
		return run_aead(vm, &arguments, result, number == CL_NATIVE_ENCRYPT_AEAD ? CL_ENCRYPT : CL_DECRYPT);
	default:
		return CL_TRAP_VM;
	}
}
