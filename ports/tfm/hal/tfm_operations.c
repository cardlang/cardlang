/*
 * tfm_operations.c - the TF-M HAL's multi-part cryptography (HAL-26, HAL-27): a PSA hash or MAC operation in the VM's
 * context for it. An operation keeps its key's serial, so it notices the key's deletion.
 */
#include <string.h>

#include "tfm_internal.h"

#define SHA256_SIZE          32u
#define ECDSA_SIGNATURE_SIZE 64u

/* A multi-part operation, in the VM's context for it. */
typedef struct {
	/* A cl_op_purpose. */
	uint8_t purpose;
	/* Its key; 0 for a digest. */
	uint32_t serial;
	union {
		psa_hash_operation_t hash;
		psa_mac_operation_t mac;
	} state;
} tfm_operation;

_Static_assert(sizeof(tfm_operation) <= CL_HAL_OP_CTX_SIZE, "CL_HAL_OP_CTX_SIZE holds an operation (HAL-27)");
_Static_assert(_Alignof(tfm_operation) <= CL_HAL_OP_CTX_ALIGN, "CL_HAL_OP_CTX_ALIGN aligns an operation (HAL-27)");

/* Its key, or NULL once deleted, even if another key now has the same identifier (HAL-26). */
static const cl_tfm_key *operation_key(cl_hal *hal, const tfm_operation *operation, bool *gone)
{
	*gone = false;
	if (operation->purpose == CL_OP_DIGEST) {
		return NULL;
	}
	const cl_tfm_key *key = cl_tfm_find_key_by_serial(hal, operation->serial);
	*gone = key == NULL;
	return key;
}

static cl_status begin_hash(tfm_operation *operation)
{
	return psa_hash_setup(&operation->state.hash, PSA_ALG_SHA_256) == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

cl_status cl_hal_op_begin(cl_hal *hal, void *context, cl_op_purpose purpose, uint32_t key, unsigned algorithm)
{
	(void)algorithm;
	tfm_operation *operation = (tfm_operation *)context;
	/* All zeros is a valid initial PSA operation. */
	memset(operation, 0, sizeof *operation);
	operation->purpose = (uint8_t)purpose;
	if (purpose == CL_OP_DIGEST) {
		return begin_hash(operation);
	}
	const cl_tfm_key *found = cl_tfm_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	operation->serial = found->serial;
	if (purpose != CL_OP_MAC) {
		return begin_hash(operation);
	}
	return psa_mac_sign_setup(&operation->state.mac, found->backend_id, CL_TFM_HMAC) == PSA_SUCCESS ? CL_OK
													: CL_FATAL;
}

cl_status cl_hal_op_update(cl_hal *hal, void *context, const cl_in *data)
{
	tfm_operation *operation = (tfm_operation *)context;
	bool gone;
	(void)operation_key(hal, operation, &gone);
	if (gone) {
		return CL_ERR_INVALID_STATE;
	}
	return operation->purpose == CL_OP_MAC
		       ? cl_tfm_feed(hal, data, 0, data->len, cl_tfm_mac_sink, &operation->state.mac)
		       : cl_tfm_feed(hal, data, 0, data->len, cl_tfm_hash_sink, &operation->state.hash);
}

cl_status cl_hal_op_abort(cl_hal *hal, void *context)
{
	(void)hal;
	tfm_operation *operation = (tfm_operation *)context;
	/* An abort ends the operation whatever it says. */
	if (operation->purpose == CL_OP_MAC) {
		(void)psa_mac_abort(&operation->state.mac);
	} else {
		(void)psa_hash_abort(&operation->state.hash);
	}
	memset(operation, 0, sizeof *operation);
	return CL_OK;
}

/* A signing operation's end: its hash, signed with the key, into the HAL's memory. */
static psa_status_t finish_signature(cl_hal *hal, tfm_operation *operation, const cl_tfm_key *key, size_t *length)
{
	uint8_t hash[SHA256_SIZE];
	psa_status_t status = psa_hash_finish(&operation->state.hash, hash, SHA256_SIZE, length);
	if (status == PSA_SUCCESS) {
		status = psa_sign_hash(key->backend_id, CL_TFM_ECDSA, hash, SHA256_SIZE, hal->work->result,
				       ECDSA_SIGNATURE_SIZE, length);
	}
	return status;
}

cl_status cl_hal_op_finish(cl_hal *hal, void *context, const cl_out *output, uint32_t *written)
{
	tfm_operation *operation = (tfm_operation *)context;
	bool gone;
	const cl_tfm_key *key = operation_key(hal, operation, &gone);
	if (gone || operation->purpose == CL_OP_VERIFY) {
		return CL_ERR_INVALID_STATE;
	}
	uint32_t size = operation->purpose == CL_OP_SIGN ? ECDSA_SIGNATURE_SIZE : SHA256_SIZE;
	if (output->cap < size) {
		/* Before finishing, so that the context is unchanged (HAL-26). */
		return CL_ERR_CAPACITY;
	}
	size_t length = 0;
	psa_status_t status;
	if (operation->purpose == CL_OP_DIGEST) {
		status = psa_hash_finish(&operation->state.hash, hal->work->result, SHA256_SIZE, &length);
	} else if (operation->purpose == CL_OP_MAC) {
		status = psa_mac_sign_finish(&operation->state.mac, hal->work->result, SHA256_SIZE, &length);
	} else {
		status = finish_signature(hal, operation, key, &length);
	}
	(void)cl_hal_op_abort(hal, context);
	if (status != PSA_SUCCESS || length != size) {
		return CL_FATAL;
	}
	return cl_tfm_write_result(output, hal->work->result, size, written);
}

cl_status cl_hal_op_finish_verify(cl_hal *hal, void *context, const cl_in *signature, bool *valid)
{
	tfm_operation *operation = (tfm_operation *)context;
	bool gone;
	const cl_tfm_key *key = operation_key(hal, operation, &gone);
	*valid = false;
	if (gone || operation->purpose != CL_OP_VERIFY) {
		return CL_ERR_INVALID_STATE;
	}
	uint8_t hash[SHA256_SIZE];
	size_t length = 0;
	psa_status_t status = psa_hash_finish(&operation->state.hash, hash, SHA256_SIZE, &length);
	(void)cl_hal_op_abort(hal, context);
	if (status != PSA_SUCCESS) {
		return CL_FATAL;
	}
	return cl_tfm_verify_hash(hal, key, hash, SHA256_SIZE, signature, valid);
}
