/*
 * tfm_keys.c - the TF-M HAL's keys (HAL-21 to HAL-24): PSA keys of TF-M's crypto service, whose material never enters
 * this partition. Persistent keys are PSA persistent keys in a range of identifiers for each application, named by the
 * key map in the journal, so they join transactions (JNL-26). Volatile and command keys are PSA volatile keys.
 */
#include <string.h>

#include "tfm_internal.h"

#define P256_POINT_SIZE 65u
#define P256_KEY_BITS   256u
#define AES128_KEY_SIZE 16u
#define KEY_SIZE        32u

/* A key map entry (JNL-26): the identifier, the backend slot, the type, and whether it's used. */
enum {
	ENTRY_ID = 0,
	ENTRY_SLOT = 4,
	ENTRY_TYPE = 5,
	ENTRY_USED = 6
};
#define ENTRY_IS_USED 1u

static psa_key_id_t backend_id(const cl_hal *hal, uint32_t slot)
{
	return (psa_key_id_t)(CL_TFM_KEY_BASE + hal->application * CL_TFM_SLOTS + slot);
}

void cl_tfm_sweep(cl_hal *hal)
{
	for (uint32_t slot = 0; slot < CL_TFM_SLOTS; slot++) {
		if (!hal->committed_slots[slot]) {
			/* There may be no such key. */
			(void)psa_destroy_key(backend_id(hal, slot));
		}
	}
}

cl_status cl_tfm_load_key_map(cl_hal *hal)
{
	uint8_t map[CL_TFM_MAP_SIZE];
	TRY(cl_tfm_journal_status(hal->store, cl_journal_read(&hal->store->journal, cl_tfm_key_map_partition(hal), 0,
							      map, CL_TFM_MAP_SIZE)));
	memset(hal->persistent_keys, 0, sizeof hal->persistent_keys);
	memset(hal->committed_slots, 0, sizeof hal->committed_slots);
	for (uint32_t i = 0; i < CL_TFM_PERSISTENT_KEYS; i++) {
		const uint8_t *entry = map + i * CL_TFM_MAP_ENTRY;
		if (entry[ENTRY_USED] != ENTRY_IS_USED || entry[ENTRY_SLOT] >= CL_TFM_SLOTS) {
			continue;
		}
		cl_tfm_key *key = &hal->persistent_keys[i];
		key->used = true;
		key->id = cl_tfm_get_le32(entry + ENTRY_ID);
		key->backend_slot = entry[ENTRY_SLOT];
		key->type = entry[ENTRY_TYPE];
		key->storage = CL_STORAGE_PERSISTENT;
		key->backend_id = backend_id(hal, key->backend_slot);
		hal->last_serial++;
		key->serial = hal->last_serial;
		hal->committed_slots[key->backend_slot] = true;
	}
	cl_tfm_sweep(hal);
	return CL_OK;
}

/* Persistent key index into the key map: one update, which joins the open transaction or commits on its own. */
static cl_status save_entry(cl_hal *hal, uint32_t index)
{
	cl_tfm_store *store = hal->store;
	const cl_tfm_key *key = &hal->persistent_keys[index];
	uint8_t entry[CL_TFM_MAP_ENTRY] = {0};
	uint32_t partition = cl_tfm_key_map_partition(hal);
	uint32_t offset = index * CL_TFM_MAP_ENTRY;
	if (key->used) {
		cl_tfm_put_le32(entry + ENTRY_ID, key->id);
		entry[ENTRY_SLOT] = key->backend_slot;
		entry[ENTRY_TYPE] = key->type;
		entry[ENTRY_USED] = ENTRY_IS_USED;
	}
	cl_status status = cl_tfm_journal_status(
		store, cl_journal_update_begin(&store->journal, partition, offset, CL_TFM_MAP_ENTRY));
	if (status == CL_OK) {
		status = cl_tfm_journal_status(
			store, cl_journal_update_write(&store->journal, offset, entry, CL_TFM_MAP_ENTRY));
	}
	if (status == CL_OK) {
		return cl_tfm_journal_status(store, cl_journal_update_end(&store->journal));
	}
	if (!store->is_down) {
		/* The update's own failure is the outcome. */
		(void)cl_journal_update_abort(&store->journal);
	}
	return status;
}

void cl_tfm_drop_volatile_keys(cl_hal *hal)
{
	for (uint32_t i = 0; i < CL_TFM_VOLATILE_KEYS; i++) {
		if (hal->volatile_keys[i].used) {
			/* The key goes either way. */
			(void)psa_destroy_key(hal->volatile_keys[i].backend_id);
		}
		memset(&hal->volatile_keys[i], 0, sizeof hal->volatile_keys[i]);
	}
}

cl_tfm_key *cl_tfm_find_key(cl_hal *hal, uint32_t id)
{
	for (unsigned i = 0; i < CL_TFM_PERSISTENT_KEYS; i++) {
		if (hal->persistent_keys[i].used && hal->persistent_keys[i].id == id) {
			return &hal->persistent_keys[i];
		}
	}
	for (unsigned i = 0; i < CL_TFM_VOLATILE_KEYS; i++) {
		if (hal->volatile_keys[i].used && hal->volatile_keys[i].id == id) {
			return &hal->volatile_keys[i];
		}
	}
	return NULL;
}

cl_tfm_key *cl_tfm_find_key_by_serial(cl_hal *hal, uint32_t serial)
{
	for (unsigned i = 0; i < CL_TFM_PERSISTENT_KEYS; i++) {
		if (hal->persistent_keys[i].used && hal->persistent_keys[i].serial == serial) {
			return &hal->persistent_keys[i];
		}
	}
	for (unsigned i = 0; i < CL_TFM_VOLATILE_KEYS; i++) {
		if (hal->volatile_keys[i].used && hal->volatile_keys[i].serial == serial) {
			return &hal->volatile_keys[i];
		}
	}
	return NULL;
}

/*
 * A key's policy: every use the profile makes of its type. AES serves CBC and GCM, and a P-256 private key ECDSA and
 * ECDH, through PSA's enrollment algorithm.
 */
static void set_policy(psa_key_attributes_t *attributes, uint8_t type, uint32_t length)
{
	switch (type) {
	case CL_KEY_AES128:
	case CL_KEY_AES256:
		psa_set_key_type(attributes, PSA_KEY_TYPE_AES);
		psa_set_key_bits(attributes, length * CHAR_BIT);
		psa_set_key_usage_flags(attributes, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
		psa_set_key_algorithm(attributes, PSA_ALG_CBC_NO_PADDING);
		psa_set_key_enrollment_algorithm(attributes, PSA_ALG_GCM);
		break;
	case CL_KEY_HMAC256:
		psa_set_key_type(attributes, PSA_KEY_TYPE_HMAC);
		psa_set_key_bits(attributes, length * CHAR_BIT);
		psa_set_key_usage_flags(attributes, PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE);
		psa_set_key_algorithm(attributes, CL_TFM_HMAC);
		break;
	case CL_KEY_EC_P256_PRIVATE:
		psa_set_key_type(attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
		psa_set_key_bits(attributes, P256_KEY_BITS);
		psa_set_key_usage_flags(attributes, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_VERIFY_HASH |
							    PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE |
							    PSA_KEY_USAGE_DERIVE);
		psa_set_key_algorithm(attributes, CL_TFM_ECDSA);
		psa_set_key_enrollment_algorithm(attributes, PSA_ALG_ECDH);
		break;
	default:
		psa_set_key_type(attributes, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
		psa_set_key_bits(attributes, P256_KEY_BITS);
		psa_set_key_usage_flags(attributes, PSA_KEY_USAGE_VERIFY_HASH | PSA_KEY_USAGE_VERIFY_MESSAGE);
		psa_set_key_algorithm(attributes, CL_TFM_ECDSA);
		break;
	}
}

/* A free entry of the persistent or the volatile keys, or NULL. */
static cl_tfm_key *free_key(cl_hal *hal, bool persistent)
{
	cl_tfm_key *table = persistent ? hal->persistent_keys : hal->volatile_keys;
	unsigned capacity = persistent ? CL_TFM_PERSISTENT_KEYS : CL_TFM_VOLATILE_KEYS;
	for (unsigned i = 0; i < capacity; i++) {
		if (!table[i].used) {
			return &table[i];
		}
	}
	return NULL;
}

/* A backend slot that neither the committed key map nor a persistent key names, or CL_TFM_SLOTS. */
static uint32_t free_backend_slot(const cl_hal *hal)
{
	bool taken[CL_TFM_SLOTS];
	memcpy(taken, hal->committed_slots, sizeof taken);
	for (unsigned i = 0; i < CL_TFM_PERSISTENT_KEYS; i++) {
		if (hal->persistent_keys[i].used) {
			taken[hal->persistent_keys[i].backend_slot] = true;
		}
	}
	uint32_t slot = 0;
	while (slot < CL_TFM_SLOTS && taken[slot]) {
		slot++;
	}
	return slot;
}

/* A persistent key's map entry, and its slot, once it's in the backend. */
static cl_status commit_persistent_key(cl_hal *hal, cl_tfm_key *key, uint32_t slot)
{
	key->backend_slot = (uint8_t)slot;
	key->is_new = hal->in_transaction;
	cl_status status = save_entry(hal, (uint32_t)(key - hal->persistent_keys));
	if (status != CL_OK) {
		/* The key goes with its entry. */
		(void)psa_destroy_key(key->backend_id);
		memset(key, 0, sizeof *key);
		return status;
	}
	if (!hal->in_transaction) {
		hal->committed_slots[slot] = true;
	}
	return CL_OK;
}

/*
 * Whether a P-256 public key is a point on the curve. A crypto service must look when it imports a key for key
 * agreement: so the point is imported for that, and dropped.
 */
static cl_status check_point(const uint8_t *point, uint32_t length)
{
	psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
	psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&attributes, P256_KEY_BITS);
	psa_set_key_algorithm(&attributes, PSA_ALG_ECDH);
	psa_key_id_t probe = 0;
	psa_status_t status = psa_import_key(&attributes, point, length, &probe);
	psa_reset_key_attributes(&attributes);
	if (status == PSA_ERROR_INVALID_ARGUMENT) {
		return CL_ERR_MALFORMED;
	}
	return status == PSA_SUCCESS && psa_destroy_key(probe) == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

/*
 * A new key, from material (when it isn't NULL) or generated by the backend. A persistent key gets a free backend slot
 * that the committed map doesn't name, and its map entry.
 */
static cl_status add_key(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const uint8_t *material,
			 uint32_t length)
{
	bool persistent = storage == CL_STORAGE_PERSISTENT;
	cl_tfm_key *key = free_key(hal, persistent);
	if (key == NULL) {
		/* BP-25 */
		return CL_ERR_CAPACITY;
	}
	/* Not every crypto service checks these when it imports a key (CRACEN's driver doesn't). */
	if (type == CL_KEY_EC_P256_PUBLIC && material != NULL) {
		TRY(check_point(material, length));
	}
	if (type == CL_KEY_EC_P256_PRIVATE && material != NULL &&
	    (length != CL_TFM_SCALAR || !cl_tfm_is_scalar(material))) {
		return CL_ERR_MALFORMED;
	}
	psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
	set_policy(&attributes, (uint8_t)type, length);
	uint32_t slot = 0;
	if (persistent) {
		slot = free_backend_slot(hal);
		if (slot == CL_TFM_SLOTS) {
			return CL_ERR_CAPACITY;
		}
		/* One left by a power cut before a sweep. */
		(void)psa_destroy_key(backend_id(hal, slot));
		psa_set_key_id(&attributes, backend_id(hal, slot));
	}
	psa_key_id_t backend = 0;
	psa_status_t psa_status = material != NULL ? psa_import_key(&attributes, material, length, &backend)
						   : psa_generate_key(&attributes, &backend);
	psa_reset_key_attributes(&attributes);
	if (psa_status != PSA_SUCCESS) {
		bool is_ec = type == CL_KEY_EC_P256_PRIVATE || type == CL_KEY_EC_P256_PUBLIC;
		return material != NULL && is_ec ? CL_ERR_MALFORMED : CL_FATAL;
	}
	memset(key, 0, sizeof *key);
	key->used = true;
	key->id = id;
	key->type = (uint8_t)type;
	key->storage = (uint8_t)storage;
	key->backend_id = backend;
	hal->last_serial++;
	key->serial = hal->last_serial;
	return persistent ? commit_persistent_key(hal, key, slot) : CL_OK;
}

cl_status cl_hal_key_info(cl_hal *hal, uint32_t id, cl_key_type *type, cl_key_storage *storage)
{
	TRY(cl_tfm_recover(hal));
	const cl_tfm_key *key = cl_tfm_find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	*type = (cl_key_type)key->type;
	*storage = (cl_key_storage)key->storage;
	return CL_OK;
}

cl_status cl_hal_key_generate(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage)
{
	TRY(cl_tfm_recover(hal));
	uint32_t length = type == CL_KEY_AES128 ? AES128_KEY_SIZE : KEY_SIZE;
#ifdef CL_TFM_TEST_HOOKS
	/* The host HAL's generation, from the deterministic generator, before the capacity check. */
	uint8_t material[CL_TFM_SCALAR_SOURCE];
	if (type == CL_KEY_EC_P256_PRIVATE) {
		TRY(cl_tfm_generate(hal, material, CL_TFM_SCALAR_SOURCE));
		uint8_t reduced[CL_TFM_SCALAR];
		cl_tfm_reduce_scalar(material, reduced);
		memcpy(material, reduced, CL_TFM_SCALAR);
		memset(reduced, 0, sizeof reduced);
	} else {
		TRY(cl_tfm_generate(hal, material, length));
	}
	cl_status status = add_key(hal, id, type, storage, material, length);
	memset(material, 0, sizeof material);
	return status;
#else
	return add_key(hal, id, type, storage, NULL, length);
#endif
}

cl_status cl_hal_key_import(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const cl_in *material)
{
	TRY(cl_tfm_recover(hal));
	const uint8_t *bytes;
	TRY(cl_tfm_read_input(hal, material, 0, &bytes));
	return add_key(hal, id, type, storage, bytes, material->len);
}

cl_status cl_hal_key_export_public(cl_hal *hal, uint32_t id, const cl_out *output, uint32_t *written)
{
	const cl_tfm_key *key = cl_tfm_find_key(hal, id);
	size_t length = 0;
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (psa_export_public_key(key->backend_id, hal->work->result, P256_POINT_SIZE, &length) != PSA_SUCCESS ||
	    length != P256_POINT_SIZE) {
		return CL_FATAL;
	}
	return cl_tfm_write_result(output, hal->work->result, P256_POINT_SIZE, written);
}

/*
 * A persistent key the committed map names is destroyed once its deletion commits: by the sweep after the commit,
 * or here, when the deletion commits on its own. One the open transaction created goes at once (JNL-26).
 */
cl_status cl_hal_key_delete(cl_hal *hal, uint32_t id)
{
	TRY(cl_tfm_recover(hal));
	cl_tfm_key *key = cl_tfm_find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (key->storage != CL_STORAGE_PERSISTENT) {
		(void)psa_destroy_key(key->backend_id);
		memset(key, 0, sizeof *key);
		return CL_OK;
	}
	cl_tfm_key was = *key;
	memset(key, 0, sizeof *key);
	cl_status status = save_entry(hal, (uint32_t)(key - hal->persistent_keys));
	if (status != CL_OK) {
		*key = was;
		return status;
	}
	if (!hal->in_transaction) {
		hal->committed_slots[was.backend_slot] = false;
	}
	if (!hal->committed_slots[was.backend_slot]) {
		(void)psa_destroy_key(was.backend_id);
	}
	return CL_OK;
}

/* Volatile: every volatile and command key (the session's end). Command: the command keys (BP-14). */
cl_status cl_hal_keys_drop(cl_hal *hal, cl_key_storage storage)
{
	TRY(cl_tfm_recover(hal));
	for (unsigned i = 0; i < CL_TFM_VOLATILE_KEYS; i++) {
		cl_tfm_key *key = &hal->volatile_keys[i];
		if (key->used && (storage == CL_STORAGE_VOLATILE || key->storage == storage)) {
			(void)psa_destroy_key(key->backend_id);
			memset(key, 0, sizeof *key);
		}
	}
	return CL_OK;
}
