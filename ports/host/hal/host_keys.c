/*
 * host_keys.c - the host HAL's key store (HAL-21 to HAL-23).
 *
 * Keys are kept as raw material and imported into PSA, as volatile keys, only for the length of one call. Persistent
 * keys join transactions: in RAM, a transaction keeps a copy of them; in the journal, they are its key map.
 */
#include <limits.h>
#include <string.h>

#include "host_internal.h"
#include "mbedtls/bignum.h"

#define P256_SCALAR_SIZE   32u
#define P256_POINT_SIZE    65u
#define P256_KEY_BITS      256u
#define AES128_KEY_SIZE    16u
#define KEY_SIZE           32u
/* A P-256 scalar is generated from this many random bytes (the Python VM's). */
#define SCALAR_SOURCE_SIZE 40u

/* The order of P-256, less one. */
static const uint8_t P256_N_MINUS_1[P256_SCALAR_SIZE] = {
	0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x50};

cl_host_key *cl_host_find_key(cl_hal *hal, uint32_t id)
{
	for (unsigned i = 0; i < CL_HOST_PERSISTENT_KEYS; i++) {
		if (hal->persistent_keys[i].used && hal->persistent_keys[i].id == id) {
			return &hal->persistent_keys[i];
		}
	}
	for (unsigned i = 0; i < CL_HOST_VOLATILE_KEYS; i++) {
		if (hal->volatile_keys[i].used && hal->volatile_keys[i].id == id) {
			return &hal->volatile_keys[i];
		}
	}
	return NULL;
}

cl_host_key *cl_host_find_key_by_serial(cl_hal *hal, uint32_t serial)
{
	for (unsigned i = 0; i < CL_HOST_PERSISTENT_KEYS; i++) {
		if (hal->persistent_keys[i].used && hal->persistent_keys[i].serial == serial) {
			return &hal->persistent_keys[i];
		}
	}
	for (unsigned i = 0; i < CL_HOST_VOLATILE_KEYS; i++) {
		if (hal->volatile_keys[i].used && hal->volatile_keys[i].serial == serial) {
			return &hal->volatile_keys[i];
		}
	}
	return NULL;
}

psa_status_t cl_host_import_key(uint8_t type, const uint8_t *material, uint32_t length, psa_algorithm_t algorithm,
				psa_key_usage_t usage, psa_key_id_t *id)
{
	psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
	switch (type) {
	case CL_KEY_AES128:
	case CL_KEY_AES256:
		psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
		break;
	case CL_KEY_HMAC256:
		psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
		break;
	case CL_KEY_EC_P256_PRIVATE:
		psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
		break;
	default:
		psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
		break;
	}
	bool is_ec = type == CL_KEY_EC_P256_PRIVATE || type == CL_KEY_EC_P256_PUBLIC;
	psa_set_key_bits(&attributes, is_ec ? P256_KEY_BITS : length * CHAR_BIT);
	psa_set_key_algorithm(&attributes, algorithm);
	psa_set_key_usage_flags(&attributes, usage);
	psa_status_t status = psa_import_key(&attributes, material, length, id);
	psa_reset_key_attributes(&attributes);
	return status;
}

/* A free entry of the persistent or the volatile keys, or NULL. */
static cl_host_key *free_key(cl_hal *hal, bool persistent)
{
	cl_host_key *table = persistent ? hal->persistent_keys : hal->volatile_keys;
	unsigned capacity = persistent ? CL_HOST_PERSISTENT_KEYS : CL_HOST_VOLATILE_KEYS;
	for (unsigned i = 0; i < capacity; i++) {
		if (!table[i].used) {
			return &table[i];
		}
	}
	return NULL;
}

static cl_status add_key(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const uint8_t *material,
			 uint32_t length)
{
	bool persistent = storage == CL_STORAGE_PERSISTENT;
	cl_host_key *key = free_key(hal, persistent);
	if (key == NULL) {
		/* BP-25 */
		return CL_ERR_CAPACITY;
	}
	if (persistent && !hal->uses_journal && !hal->in_transaction && cl_host_cuts_power(hal)) {
		return CL_FATAL;
	}
	memset(key, 0, sizeof *key);
	key->used = true;
	key->id = id;
	key->type = (uint8_t)type;
	key->storage = (uint8_t)storage;
	hal->last_serial++;
	key->serial = hal->last_serial;
	key->material_length = (uint8_t)length;
	memcpy(key->material, material, length);
	if (persistent && hal->uses_journal) {
		cl_status status = cl_host_save_persistent_key(hal, (unsigned)(key - hal->persistent_keys));
		if (status != CL_OK) {
			memset(key, 0, sizeof *key);
		}
		return status;
	}
	return CL_OK;
}

cl_status cl_hal_key_info(cl_hal *hal, uint32_t id, cl_key_type *type, cl_key_storage *storage)
{
	TRY(cl_host_recover(hal));
	const cl_host_key *key = cl_host_find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	*type = (cl_key_type)key->type;
	*storage = (cl_key_storage)key->storage;
	return CL_OK;
}

/* d = 1 + (x mod (n - 1)), for 40 bytes x: a P-256 scalar as the Python VM makes one. In place. */
static cl_status reduce_scalar(uint8_t *material)
{
	mbedtls_mpi value;
	mbedtls_mpi modulus;
	mbedtls_mpi_init(&value);
	mbedtls_mpi_init(&modulus);
	int error = mbedtls_mpi_read_binary(&value, material, SCALAR_SOURCE_SIZE);
	if (error == 0) {
		error = mbedtls_mpi_read_binary(&modulus, P256_N_MINUS_1, P256_SCALAR_SIZE);
	}
	if (error == 0) {
		error = mbedtls_mpi_mod_mpi(&value, &value, &modulus);
	}
	if (error == 0) {
		error = mbedtls_mpi_add_int(&value, &value, 1);
	}
	if (error == 0) {
		error = mbedtls_mpi_write_binary(&value, material, P256_SCALAR_SIZE);
	}
	mbedtls_mpi_free(&value);
	mbedtls_mpi_free(&modulus);
	return error == 0 ? CL_OK : CL_FATAL;
}

/*
 * The Python VM's generation: random bytes for AES and HMAC; for P-256, d = 1 + (40 random bytes mod (n - 1)).
 * The generator runs before the capacity check, as in the Python VM.
 */
cl_status cl_hal_key_generate(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage)
{
	TRY(cl_host_recover(hal));
	uint8_t material[SCALAR_SOURCE_SIZE];
	uint32_t length = type == CL_KEY_AES128 ? AES128_KEY_SIZE : KEY_SIZE;
	if (type == CL_KEY_EC_P256_PRIVATE) {
		TRY(cl_host_generate(hal, material, SCALAR_SOURCE_SIZE));
		TRY(reduce_scalar(material));
	} else {
		TRY(cl_host_generate(hal, material, length));
	}
	cl_status status = add_key(hal, id, type, storage, material, length);
	memset(material, 0, sizeof material);
	return status;
}

cl_status cl_hal_key_import(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const cl_in *material)
{
	TRY(cl_host_recover(hal));
	const uint8_t *bytes;
	TRY(cl_host_read_input(hal, material, 0, &bytes));
	if (type == CL_KEY_EC_P256_PRIVATE || type == CL_KEY_EC_P256_PUBLIC) {
		/* A valid scalar or point. */
		psa_key_id_t key;
		if (cl_host_import_key((uint8_t)type, bytes, material->len, CL_HOST_ECDSA, PSA_KEY_USAGE_VERIFY_HASH,
				       &key) != PSA_SUCCESS) {
			return CL_ERR_MALFORMED;
		}
		/* It was only a check. */
		(void)psa_destroy_key(key);
	}
	return add_key(hal, id, type, storage, bytes, material->len);
}

/* The public point of an EC key, 65 bytes, into destination. */
static cl_status export_point(const cl_host_key *key, uint8_t *destination)
{
	if (key->type == CL_KEY_EC_P256_PUBLIC) {
		memcpy(destination, key->material, P256_POINT_SIZE);
		return CL_OK;
	}
	psa_key_id_t id;
	size_t length = 0;
	if (cl_host_import_key(key->type, key->material, key->material_length, CL_HOST_ECDSA, 0, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status = psa_export_public_key(id, destination, P256_POINT_SIZE, &length);
	/* A key for one use. */
	(void)psa_destroy_key(id);
	return status == PSA_SUCCESS && length == P256_POINT_SIZE ? CL_OK : CL_FATAL;
}

cl_status cl_hal_key_export_public(cl_hal *hal, uint32_t id, const cl_out *output, uint32_t *written)
{
	const cl_host_key *key = cl_host_find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	TRY(export_point(key, hal->result));
	return cl_host_write_result(output, hal->result, P256_POINT_SIZE, written);
}

cl_status cl_hal_key_delete(cl_hal *hal, uint32_t id)
{
	TRY(cl_host_recover(hal));
	cl_host_key *key = cl_host_find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (key->storage == CL_STORAGE_PERSISTENT && hal->uses_journal) {
		cl_host_key was = *key;
		memset(key, 0, sizeof *key);
		cl_status status = cl_host_save_persistent_key(hal, (unsigned)(key - hal->persistent_keys));
		if (status != CL_OK) {
			*key = was;
		}
		return status;
	}
	if (key->storage == CL_STORAGE_PERSISTENT && !hal->in_transaction && cl_host_cuts_power(hal)) {
		return CL_FATAL;
	}
	memset(key, 0, sizeof *key);
	return CL_OK;
}

/* Volatile: every volatile and command key (the session's end). Command: the command keys (BP-14). */
cl_status cl_hal_keys_drop(cl_hal *hal, cl_key_storage storage)
{
	TRY(cl_host_recover(hal));
	for (unsigned i = 0; i < CL_HOST_VOLATILE_KEYS; i++) {
		if (storage == CL_STORAGE_VOLATILE || hal->volatile_keys[i].storage == storage) {
			memset(&hal->volatile_keys[i], 0, sizeof hal->volatile_keys[i]);
		}
	}
	return CL_OK;
}
