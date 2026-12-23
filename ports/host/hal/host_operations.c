/*
 * host_operations.c - the host HAL's multi-part cryptography (HAL-26, HAL-27): a PSA hash or MAC operation in the
 * VM's context for it. An operation keeps its key's serial, so it notices the key's deletion.
 */
#include <string.h>

#include "host_internal.h"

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
} host_operation;

_Static_assert(sizeof(host_operation) <= CL_HAL_OP_CTX_SIZE, "CL_HAL_OP_CTX_SIZE holds a host operation (HAL-27)");
_Static_assert(_Alignof(host_operation) <= CL_HAL_OP_CTX_ALIGN, "CL_HAL_OP_CTX_ALIGN aligns a host operation (HAL-27)");

uint32_t cl_host_op_size(void)
{
	return (uint32_t)sizeof(host_operation);
}

/* Its key, or NULL once deleted, even if another key now has the same identifier (HAL-26). */
static const cl_host_key *operation_key(cl_hal *hal, const host_operation *operation, bool *gone)
{
	*gone = false;
	if (operation->purpose == CL_OP_DIGEST) {
		return NULL;
	}
	const cl_host_key *key = cl_host_find_key_by_serial(hal, operation->serial);
	*gone = key == NULL;
	return key;
}

static cl_status begin_hash(host_operation *operation)
{
	return psa_hash_setup(&operation->state.hash, PSA_ALG_SHA_256) == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

cl_status cl_hal_op_begin(cl_hal *hal, void *context, cl_op_purpose purpose, uint32_t key, unsigned algorithm)
{
	(void)algorithm;
	host_operation *operation = (host_operation *)context;
	/* All zeros is a valid initial PSA operation. */
	memset(operation, 0, sizeof *operation);
	operation->purpose = (uint8_t)purpose;
	if (purpose == CL_OP_DIGEST) {
		return begin_hash(operation);
	}
	const cl_host_key *found = cl_host_find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	operation->serial = found->serial;
	if (purpose != CL_OP_MAC) {
		return begin_hash(operation);
	}
	psa_key_id_t id;
	if (cl_host_import_key(found->type, found->material, found->material_length, CL_HOST_HMAC,
			       PSA_KEY_USAGE_SIGN_MESSAGE, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	/* The operation keeps what it needs of the key. */
	psa_status_t status = psa_mac_sign_setup(&operation->state.mac, id, CL_HOST_HMAC);
	(void)psa_destroy_key(id);
	return status == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

cl_status cl_hal_op_update(cl_hal *hal, void *context, const cl_in *data)
{
	host_operation *operation = (host_operation *)context;
	bool gone;
	(void)operation_key(hal, operation, &gone);
	if (gone) {
		return CL_ERR_INVALID_STATE;
	}
	const uint8_t *bytes;
	TRY(cl_host_read_input(hal, data, 0, &bytes));
	psa_status_t status = operation->purpose == CL_OP_MAC
				      ? psa_mac_update(&operation->state.mac, bytes, data->len)
				      : psa_hash_update(&operation->state.hash, bytes, data->len);
	return status == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

cl_status cl_hal_op_abort(cl_hal *hal, void *context)
{
	(void)hal;
	host_operation *operation = (host_operation *)context;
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
static psa_status_t finish_signature(cl_hal *hal, host_operation *operation, const cl_host_key *key, size_t *length)
{
	uint8_t hash[SHA256_SIZE];
	psa_key_id_t id = 0;
	psa_status_t status = psa_hash_finish(&operation->state.hash, hash, SHA256_SIZE, length);
	if (status == PSA_SUCCESS) {
		status = cl_host_import_key(key->type, key->material, key->material_length, CL_HOST_ECDSA,
					    PSA_KEY_USAGE_SIGN_HASH, &id);
	}
	if (status == PSA_SUCCESS) {
		status = psa_sign_hash(id, CL_HOST_ECDSA, hash, SHA256_SIZE, hal->result, ECDSA_SIGNATURE_SIZE, length);
		/* A key for one use. */
		(void)psa_destroy_key(id);
	}
	return status;
}

cl_status cl_hal_op_finish(cl_hal *hal, void *context, const cl_out *output, uint32_t *written)
{
	host_operation *operation = (host_operation *)context;
	bool gone;
	const cl_host_key *key = operation_key(hal, operation, &gone);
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
		status = psa_hash_finish(&operation->state.hash, hal->result, SHA256_SIZE, &length);
	} else if (operation->purpose == CL_OP_MAC) {
		status = psa_mac_sign_finish(&operation->state.mac, hal->result, SHA256_SIZE, &length);
	} else {
		status = finish_signature(hal, operation, key, &length);
	}
	(void)cl_hal_op_abort(hal, context);
	if (status != PSA_SUCCESS || length != size) {
		return CL_FATAL;
	}
	return cl_host_write_result(output, hal->result, size, written);
}

cl_status cl_hal_op_finish_verify(cl_hal *hal, void *context, const cl_in *signature, bool *valid)
{
	host_operation *operation = (host_operation *)context;
	bool gone;
	const cl_host_key *key = operation_key(hal, operation, &gone);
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
	return cl_host_verify(hal, key, true, hash, SHA256_SIZE, signature, valid);
}
