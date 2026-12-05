/*
 * hal_host.c - the host HAL (vm/hal.md), a port of the Python VM's src/cardlang/pyvm/hal.py:
 * - storage with atomic updates, transactions and recovery (HAL-15 to HAL-20). Recovery is immediate: a power loss
 *   injected at a commit (the interrupt hook) undoes it, then the call returns CL_FATAL, which the VM reports as
 *   "no result" (VEX-43, HAL-6). A commit is a transaction's end, or an atomic update or a persistent key change
 *   made outside a transaction;
 * - the key store (HAL-21 to HAL-23);
 * - cryptography through Mbed TLS: PSA Crypto for hashes, HMAC, deterministic ECDSA (RFC 6979, as the
 *   Python VM), ECDH and AES-CBC; mbedtls_hkdf for HKDF; and the bignum module to reduce generated EC scalars;
 * - the deterministic generator of the test hook: SHA-256(seed || counter), as the Python VM's (HAL-31);
 * - the resources of the test-only catalog (V-33);
 * - storage in the journal, after cl_host_use_journal: the partition and the persistent keys on a simulated flash
 *   (vm/journal.md), where the test hook's power cut is a real one, and recovery runs at the next call.
 *
 * Every function computes its result into the HAL's own memory first, and checks the output's capacity last
 * (HAL-8, HAL-10, HAL-13).
 */
#include <limits.h>
#include <string.h>

#include "hal_host.h"
#include "mbedtls/bignum.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "psa/crypto.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		cl_status status_ = (call);                                                                            \
		if (status_ != CL_OK) {                                                                                \
			return status_;                                                                                \
		}                                                                                                      \
	} while (0)

#define ECDSA_SHA256 PSA_ALG_DETERMINISTIC_ECDSA(PSA_ALG_SHA_256)
#define HMAC_SHA256  PSA_ALG_HMAC(PSA_ALG_SHA_256)

/* The sizes of the algorithms' results and parameters, in bytes. */
#define SHA256_SIZE          32u
#define ECDSA_SIGNATURE_SIZE 64u
#define P256_SCALAR_SIZE     32u
#define P256_POINT_SIZE      65u
#define P256_KEY_BITS        256u
#define ECDH_SECRET_SIZE     32u
#define AES128_KEY_SIZE      16u
#define KEY_SIZE             32u
#define AES_BLOCK_SIZE       16u
#define GCM_NONCE_SIZE       12u
#define GCM_TAG_SIZE         16u
#define HKDF_MAX_LENGTH      (255u * SHA256_SIZE)
/* An uncompressed point starts with this byte. */
#define UNCOMPRESSED_POINT   0x04u
/* A P-256 scalar is generated from this many random bytes (the Python VM's). */
#define SCALAR_SOURCE_SIZE   40u
/* The generator's counter, big-endian after the seed. */
#define COUNTER_SIZE         8u

/* The journal's records that commit (JNL-9): a commit record, or a segment with its commit bit. */
#define COMMIT_RECORD     0xC0u
#define SEGMENT_RECORD    0x5Eu
#define SEGMENT_COMMITS   0x01u
#define RECORD_HEAD_BYTES 2u

/* The simulated flash: its program unit and erased value, and the journal's geometry on it (JNL-29). */
#define FLASH_PROGRAM_UNIT 8u
#define FLASH_ERASED       0xFFu
#define JOURNAL_PARTITIONS 2u
#define LOG_SECTORS        8u
#define SPARE_SECTORS      1u
#define STAGING_SIZE       256u
#define INDEX_ENTRIES      128u
#define ALLOWANCE          64u
/* What a sector holds of a page: all but its header and its two confirmations, in 8-byte units. */
#define PAGE_HEADER        32u
#define CONFIRMATIONS      16u

/* The journal's partitions: the data, then the key map. */
enum {
	DATA_PARTITION = 0,
	KEY_MAP_PARTITION = 1
};

/* A persistent key in the key map (JNL-26): used, type, storage, length, identifier, serial, material. */
enum {
	ENTRY_USED = 0,
	ENTRY_TYPE = 1,
	ENTRY_STORAGE = 2,
	ENTRY_LENGTH = 3,
	ENTRY_ID = 4,
	ENTRY_SERIAL = 8,
	ENTRY_MATERIAL = 12
};

#define KEY_MAP_SIZE (CL_HOST_PERSISTENT_KEYS * CL_HOST_KEY_MAP_ENTRY)

bool cl_host_hal_init(cl_hal *hal)
{
	memset(hal, 0, sizeof *hal);
	/* The Python VM's default seed. */
	static const char seed[] = "cardlang-test-drbg";
	memcpy(hal->seed, seed, sizeof seed - 1);
	hal->seed_length = (uint32_t)(sizeof seed - 1);
	return psa_crypto_init() == PSA_SUCCESS;
}

static cl_status format_journal(cl_hal *hal, uint32_t size);

void cl_host_create_partition(cl_hal *hal, uint32_t size)
{
	/* A new partition reads as zero (HAL-15). */
	memset(hal->partition, 0, sizeof hal->partition);
	memset(hal->persistent_keys, 0, sizeof hal->persistent_keys);
	hal->partition_exists = true;
	hal->partition_size = size;
	hal->in_transaction = false;
	hal->update.is_open = false;
	if (hal->uses_journal) {
		/* A failure stops the flash, and the next call reports it. */
		(void)format_journal(hal, size);
	}
}

void cl_host_delete_partition(cl_hal *hal)
{
	hal->partition_exists = false;
	hal->partition_size = 0;
	hal->in_transaction = false;
	memset(hal->persistent_keys, 0, sizeof hal->persistent_keys);
}

static uint8_t *current_partition(cl_hal *hal)
{
	return hal->in_transaction ? hal->shadow : hal->partition;
}

/* A commit is happening: whether the test hook cuts the power at this one. */
static bool cuts_power(cl_hal *hal)
{
	if (hal->cut_at_commit == 0) {
		return false;
	}
	hal->cut_at_commit--;
	return hal->cut_at_commit == 0;
}

static int flash_read(void *context, uint32_t address, uint8_t *destination, uint32_t length)
{
	cl_hal *hal = (cl_hal *)context;
	memcpy(destination, hal->flash_memory + address, length);
	return 0;
}

/*
 * A commit program is a commit record or a self-committing segment (JNL-9). The test hook cuts the power there,
 * before any of it reaches the flash: the commit is out, as the hook's scenarios expect, and the journal stops.
 */
static int flash_program(void *context, uint32_t address, const uint8_t *source, uint32_t length)
{
	cl_hal *hal = (cl_hal *)context;
	bool commits =
		length >= RECORD_HEAD_BYTES &&
		(source[0] == COMMIT_RECORD || (source[0] == SEGMENT_RECORD && (source[1] & SEGMENT_COMMITS) != 0));
	if (commits && cuts_power(hal)) {
		hal->is_down = true;
		return 1;
	}
	for (uint32_t i = 0; i < length; i++) {
		/* NOR flash: a program only clears bits. */
		hal->flash_memory[address + i] &= source[i];
	}
	return 0;
}

static int flash_erase(void *context, uint32_t sector)
{
	cl_hal *hal = (cl_hal *)context;
	memset(hal->flash_memory + sector * CL_HOST_FLASH_SECTOR, FLASH_ERASED, CL_HOST_FLASH_SECTOR);
	return 0;
}

/*
 * The geometry: 4 KB sectors and 8-byte program units; 8 log sectors and one spare; a 256-byte staging buffer. It gives
 * a transaction capacity of about 19 KB and an atomic capacity above CL_HOST_ATOMIC (JNL-29).
 */
void cl_host_use_journal(cl_hal *hal)
{
	hal->uses_journal = true;
	hal->flash.sector_size = CL_HOST_FLASH_SECTOR;
	hal->flash.program_unit = FLASH_PROGRAM_UNIT;
	hal->flash.erase_value = FLASH_ERASED;
	hal->flash.read = flash_read;
	hal->flash.program = flash_program;
	hal->flash.erase = flash_erase;
	hal->flash.ctx = hal;
	hal->layout.partition_count = JOURNAL_PARTITIONS;
	hal->layout.log_sectors = LOG_SECTORS;
	hal->layout.spares = SPARE_SECTORS;
	hal->layout.staging_size = STAGING_SIZE;
	hal->layout.index_entries = INDEX_ENTRIES;
	hal->layout.allowance = ALLOWANCE;
	hal->layout.capacity = 0;
}

/* A journal status as a HAL status. Anything but these stops the flash. */
static cl_status journal_status(cl_hal *hal, cl_journal_status status)
{
	switch (status) {
	case CL_JOURNAL_OK:
		return CL_OK;
	case CL_JOURNAL_TXN_CAPACITY:
		return CL_TXN_CAPACITY;
	case CL_JOURNAL_COMMIT_FAILED:
		return CL_COMMIT_FAILED;
	default:
		hal->is_down = true;
		return CL_FATAL;
	}
}

/* The places of a 32-bit number's bytes, from the lowest. The byte at place i is shifted by i bytes. */
enum {
	SECOND = 1,
	THIRD = 2,
	FOURTH = 3
};

static void put_le32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[SECOND] = (uint8_t)(value >> (SECOND * CHAR_BIT));
	bytes[THIRD] = (uint8_t)(value >> (THIRD * CHAR_BIT));
	bytes[FOURTH] = (uint8_t)(value >> (FOURTH * CHAR_BIT));
}

static uint32_t get_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[SECOND] << (SECOND * CHAR_BIT)) |
	       ((uint32_t)bytes[THIRD] << (THIRD * CHAR_BIT)) | ((uint32_t)bytes[FOURTH] << (FOURTH * CHAR_BIT));
}

/*
 * A persistent key in the key map. The host has no secure key store, so its key map holds the material, where a
 * device's holds a backend key's identifier (JNL-26).
 */
static void key_to_entry(const cl_host_key *key, uint8_t *entry)
{
	memset(entry, 0, CL_HOST_KEY_MAP_ENTRY);
	entry[ENTRY_USED] = key->used;
	entry[ENTRY_TYPE] = key->type;
	entry[ENTRY_STORAGE] = key->storage;
	entry[ENTRY_LENGTH] = key->material_length;
	put_le32(entry + ENTRY_ID, key->id);
	put_le32(entry + ENTRY_SERIAL, key->serial);
	memcpy(entry + ENTRY_MATERIAL, key->material, sizeof key->material);
}

static void entry_to_key(const uint8_t *entry, cl_host_key *key)
{
	memset(key, 0, sizeof *key);
	key->used = entry[ENTRY_USED] != 0;
	key->type = entry[ENTRY_TYPE];
	key->storage = entry[ENTRY_STORAGE];
	key->material_length = entry[ENTRY_LENGTH];
	key->id = get_le32(entry + ENTRY_ID);
	key->serial = get_le32(entry + ENTRY_SERIAL);
	memcpy(key->material, entry + ENTRY_MATERIAL, sizeof key->material);
}

static cl_status load_persistent_keys(cl_hal *hal)
{
	uint8_t entry[CL_HOST_KEY_MAP_ENTRY];
	for (unsigned i = 0; i < CL_HOST_PERSISTENT_KEYS; i++) {
		TRY(journal_status(hal, cl_journal_read(&hal->journal, KEY_MAP_PARTITION, i * CL_HOST_KEY_MAP_ENTRY,
							entry, CL_HOST_KEY_MAP_ENTRY)));
		entry_to_key(entry, &hal->persistent_keys[i]);
		if (hal->persistent_keys[i].used && hal->persistent_keys[i].serial > hal->last_serial) {
			hal->last_serial = hal->persistent_keys[i].serial;
		}
	}
	return CL_OK;
}

/* Persistent key i into the key map: one update, which joins the open transaction or commits on its own. */
static cl_status save_persistent_key(cl_hal *hal, unsigned i)
{
	uint8_t entry[CL_HOST_KEY_MAP_ENTRY];
	key_to_entry(&hal->persistent_keys[i], entry);
	cl_status status =
		journal_status(hal, cl_journal_update_begin(&hal->journal, KEY_MAP_PARTITION, i * CL_HOST_KEY_MAP_ENTRY,
							    CL_HOST_KEY_MAP_ENTRY));
	if (status == CL_OK) {
		status = journal_status(hal, cl_journal_update_write(&hal->journal, i * CL_HOST_KEY_MAP_ENTRY, entry,
								     CL_HOST_KEY_MAP_ENTRY));
	}
	if (status == CL_OK) {
		return journal_status(hal, cl_journal_update_end(&hal->journal));
	}
	if (!hal->is_down) {
		/* The update's own failure is the outcome. */
		(void)cl_journal_update_abort(&hal->journal);
	}
	return status;
}

static cl_status format_journal(cl_hal *hal, uint32_t size)
{
	uint32_t data = size != 0 ? size : 1;
	uint32_t page = CL_HOST_FLASH_SECTOR - PAGE_HEADER - CONFIRMATIONS;
	hal->layout.partition_sizes[DATA_PARTITION] = data;
	hal->layout.partition_sizes[KEY_MAP_PARTITION] = KEY_MAP_SIZE;
	hal->flash.sector_count =
		(data + KEY_MAP_SIZE + page - 1) / page + hal->layout.spares + hal->layout.log_sectors;
	if (hal->flash.sector_count > CL_HOST_FLASH_SECTORS) {
		hal->is_down = true;
		return CL_FATAL;
	}
	/* A new device: the journal formats it (JNL-6). */
	memset(hal->flash_memory, FLASH_ERASED, sizeof hal->flash_memory);
	hal->is_down = false;
	return journal_status(hal, cl_journal_open(&hal->journal, &hal->flash, &hal->layout));
}

/* After a power cut the device starts again: the journal recovers, and what was in RAM is gone (HAL-6, VEX-43). */
static cl_status recover(cl_hal *hal)
{
	if (!hal->uses_journal || !hal->is_down || !hal->partition_exists) {
		return CL_OK;
	}
	hal->is_down = false;
	hal->in_transaction = false;
	hal->update.is_open = false;
	memset(hal->volatile_keys, 0, sizeof hal->volatile_keys);
	TRY(journal_status(hal, cl_journal_open(&hal->journal, &hal->flash, &hal->layout)));
	return load_persistent_keys(hal);
}

void cl_host_restart(cl_hal *hal)
{
	if (hal->uses_journal && hal->partition_exists) {
		/* The next call recovers, as after a power cut. */
		hal->is_down = true;
	}
}

static cl_status journal_read(cl_hal *hal, uint32_t offset, uint8_t *destination, uint32_t length)
{
	TRY(recover(hal));
	if (offset > hal->partition_size || length > hal->partition_size - offset) {
		return CL_FATAL;
	}
	return journal_status(hal, cl_journal_read(&hal->journal, DATA_PARTITION, offset, destination, length));
}

static cl_status journal_update_begin(cl_hal *hal, uint32_t offset, uint32_t length)
{
	TRY(recover(hal));
	if (hal->update.is_open || offset > hal->partition_size || length > hal->partition_size - offset) {
		return CL_FATAL;
	}
	if (length > CL_HOST_ATOMIC) {
		return CL_TXN_CAPACITY;
	}
	TRY(journal_status(hal, cl_journal_update_begin(&hal->journal, DATA_PARTITION, offset, length)));
	hal->update.is_open = true;
	hal->update.offset = offset;
	hal->update.length = length;
	return CL_OK;
}

static cl_status journal_update_end(cl_hal *hal)
{
	if (!hal->update.is_open) {
		return CL_FATAL;
	}
	hal->update.is_open = false;
	return journal_status(hal, cl_journal_update_end(&hal->journal));
}

uint32_t cl_hal_storage_size(cl_hal *hal)
{
	(void)hal;
	return CL_HOST_PARTITION;
}

uint32_t cl_hal_atomic_capacity(cl_hal *hal)
{
	(void)hal;
	return CL_HOST_ATOMIC;
}

cl_status cl_hal_read(cl_hal *hal, uint32_t off, uint8_t *dst, uint32_t n)
{
	if (hal->uses_journal) {
		return journal_read(hal, off, dst, n);
	}
	if (off > CL_HOST_PARTITION || n > CL_HOST_PARTITION - off) {
		return CL_FATAL;
	}
	/* An open update is invisible (HAL-20). */
	memcpy(dst, current_partition(hal) + off, n);
	return CL_OK;
}

cl_status cl_hal_update_begin(cl_hal *hal, uint32_t off, uint32_t len)
{
	if (hal->uses_journal) {
		return journal_update_begin(hal, off, len);
	}
	if (hal->update.is_open || off > CL_HOST_PARTITION || len > CL_HOST_PARTITION - off) {
		return CL_FATAL;
	}
	if (len > CL_HOST_ATOMIC) {
		return CL_TXN_CAPACITY;
	}
	if (hal->in_transaction && hal->pending_bytes + len > CL_HOST_TXN) {
		return CL_TXN_CAPACITY;
	}
	hal->update.is_open = true;
	hal->update.offset = off;
	hal->update.length = len;
	memcpy(hal->update.data, current_partition(hal) + off, len);
	return CL_OK;
}

cl_status cl_hal_update_write(cl_hal *hal, uint32_t off, const uint8_t *src, uint32_t n)
{
	if (!hal->update.is_open || off < hal->update.offset || n > hal->update.length - (off - hal->update.offset)) {
		return CL_FATAL;
	}
	if (hal->uses_journal) {
		return journal_status(hal, cl_journal_update_write(&hal->journal, off, src, n));
	}
	memcpy(hal->update.data + (off - hal->update.offset), src, n);
	return CL_OK;
}

cl_status cl_hal_update_end(cl_hal *hal)
{
	if (hal->uses_journal) {
		return journal_update_end(hal);
	}
	if (!hal->update.is_open) {
		return CL_FATAL;
	}
	if (!hal->in_transaction && cuts_power(hal)) {
		/* An update on its own commits. */
		hal->update.is_open = false;
		return CL_FATAL;
	}
	memcpy(current_partition(hal) + hal->update.offset, hal->update.data, hal->update.length);
	if (hal->in_transaction) {
		hal->pending_bytes += hal->update.length;
	}
	hal->update.is_open = false;
	return CL_OK;
}

cl_status cl_hal_update_abort(cl_hal *hal)
{
	if (hal->uses_journal && hal->update.is_open && !hal->is_down) {
		/* An abort can't fail in a way the caller could act on. */
		(void)cl_journal_update_abort(&hal->journal);
	}
	hal->update.is_open = false;
	return CL_OK;
}

cl_status cl_hal_copy(cl_hal *hal, uint32_t dst_off, uint32_t src_off, uint32_t n)
{
	if (hal->uses_journal) {
		/* The whole source first (HAL-18). */
		if (n > CL_HOST_ATOMIC) {
			return CL_TXN_CAPACITY;
		}
		TRY(journal_read(hal, src_off, hal->result, n));
		TRY(journal_update_begin(hal, dst_off, n));
		cl_status status = journal_status(hal, cl_journal_update_write(&hal->journal, dst_off, hal->result, n));
		if (status != CL_OK) {
			(void)cl_hal_update_abort(hal);
			return status;
		}
		return journal_update_end(hal);
	}
	if (src_off > CL_HOST_PARTITION || n > CL_HOST_PARTITION - src_off) {
		return CL_FATAL;
	}
	cl_status status = cl_hal_update_begin(hal, dst_off, n);
	if (status != CL_OK) {
		return status;
	}
	/* The whole source first (HAL-18). */
	memmove(hal->update.data, current_partition(hal) + src_off, n);
	return cl_hal_update_end(hal);
}

/* Persistent key changes join the transaction (HAL-19, BP-24). */
cl_status cl_hal_txn_begin(cl_hal *hal)
{
	if (hal->in_transaction) {
		return CL_FATAL;
	}
	if (hal->uses_journal) {
		TRY(recover(hal));
		TRY(journal_status(hal, cl_journal_txn_begin(&hal->journal)));
		hal->in_transaction = true;
		return CL_OK;
	}
	memcpy(hal->shadow, hal->partition, CL_HOST_PARTITION);
	memcpy(hal->saved_keys, hal->persistent_keys, sizeof hal->persistent_keys);
	hal->in_transaction = true;
	hal->pending_bytes = 0;
	return CL_OK;
}

cl_status cl_hal_txn_abort(cl_hal *hal)
{
	if (hal->uses_journal) {
		/* The key map rolls back with the data. */
		bool was_in_transaction = hal->in_transaction;
		hal->in_transaction = false;
		if (!was_in_transaction || hal->is_down) {
			return CL_OK;
		}
		TRY(journal_status(hal, cl_journal_txn_abort(&hal->journal)));
		return load_persistent_keys(hal);
	}
	if (hal->in_transaction) {
		memcpy(hal->persistent_keys, hal->saved_keys, sizeof hal->persistent_keys);
	}
	hal->in_transaction = false;
	return CL_OK;
}

cl_status cl_hal_txn_commit(cl_hal *hal)
{
	if (!hal->in_transaction) {
		return CL_FATAL;
	}
	if (hal->uses_journal) {
		hal->in_transaction = false;
		cl_status status = journal_status(hal, cl_journal_txn_commit(&hal->journal));
		if (status == CL_COMMIT_FAILED) {
			/* Rolled back. */
			TRY(load_persistent_keys(hal));
		}
		return status;
	}
	if (cuts_power(hal)) {
		/* The test hook: power loss during the commit, and recovery undoes the transaction. */
		(void)cl_hal_txn_abort(hal);
		return CL_FATAL;
	}
	memcpy(hal->partition, hal->shadow, CL_HOST_PARTITION);
	hal->in_transaction = false;
	return CL_OK;
}

/* An input's bytes: its pointer, or a persistent input read whole into the HAL's memory (HAL-11). */
static const uint8_t *input_bytes(cl_hal *hal, const cl_in *input, unsigned slot, cl_status *status)
{
	*status = CL_OK;
	if (input->ptr != NULL) {
		return input->ptr;
	}
	if (input->len > CL_HOST_PARTITION) {
		*status = CL_FATAL;
		return NULL;
	}
	if (input->len != 0) {
		*status = input->read(input, 0, hal->inputs[slot], input->len);
	}
	return hal->inputs[slot];
}

#define IN(var, desc, slot)                                                                                            \
	cl_status s_##var;                                                                                             \
	const uint8_t *var = input_bytes(hal, (desc), (slot), &s_##var);                                               \
	if (s_##var != CL_OK)                                                                                          \
	return s_##var

/* Writes a computed result: capacity last (HAL-10). */
static cl_status write_result(const cl_out *output, const uint8_t *source, uint32_t length, uint32_t *written)
{
	if (length > output->cap) {
		return CL_ERR_CAPACITY;
	}
	if (output->ptr != NULL) {
		memmove(output->ptr, source, length);
	} else if (length != 0) {
		cl_status status = output->write(output, 0, source, length);
		if (status != CL_OK) {
			return status;
		}
	}
	if (written != NULL) {
		*written = length;
	}
	return CL_OK;
}

/* The deterministic generator: SHA-256 of the seed and a counter (HAL-31). */
static cl_status generate(cl_hal *hal, uint8_t *destination, uint32_t length)
{
	uint8_t block[CL_HOST_SEED + COUNTER_SIZE];
	uint8_t hash[SHA256_SIZE];
	memcpy(block, hal->seed, hal->seed_length);
	for (uint32_t done = 0; done < length;) {
		uint64_t counter = hal->counter;
		hal->counter++;
		for (int i = 0; i < (int)COUNTER_SIZE; i++) {
			block[hal->seed_length + (uint32_t)i] =
				(uint8_t)(counter >> (CHAR_BIT * ((int)COUNTER_SIZE - 1 - i)));
		}
		size_t hash_length = 0;
		if (psa_hash_compute(PSA_ALG_SHA_256, block, hal->seed_length + COUNTER_SIZE, hash, sizeof hash,
				     &hash_length) != PSA_SUCCESS) {
			return CL_FATAL;
		}
		uint32_t chunk_length = length - done < SHA256_SIZE ? length - done : SHA256_SIZE;
		memcpy(destination + done, hash, chunk_length);
		done += chunk_length;
	}
	memset(hash, 0, sizeof hash);
	return CL_OK;
}

static cl_host_key *find_key(cl_hal *hal, uint32_t id)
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

static cl_host_key *find_key_by_serial(cl_hal *hal, uint32_t serial)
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

/* The key's material as a PSA volatile key, for one use. */
static psa_status_t import_key(uint8_t type, const uint8_t *material, uint32_t length, psa_algorithm_t algorithm,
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

static cl_status add_key(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const uint8_t *material,
			 uint32_t length)
{
	bool persistent = storage == CL_STORAGE_PERSISTENT;
	cl_host_key *table = persistent ? hal->persistent_keys : hal->volatile_keys;
	cl_host_key *key = NULL;
	unsigned capacity = persistent ? CL_HOST_PERSISTENT_KEYS : CL_HOST_VOLATILE_KEYS;
	for (unsigned i = 0; i < capacity; i++) {
		if (!table[i].used) {
			key = &table[i];
			break;
		}
	}
	if (key == NULL) {
		/* BP-25 */
		return CL_ERR_CAPACITY;
	}
	if (persistent && !hal->uses_journal && !hal->in_transaction && cuts_power(hal)) {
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
		cl_status status = save_persistent_key(hal, (unsigned)(key - hal->persistent_keys));
		if (status != CL_OK) {
			memset(key, 0, sizeof *key);
		}
		return status;
	}
	return CL_OK;
}

cl_status cl_hal_key_info(cl_hal *hal, uint32_t id, cl_key_type *type, cl_key_storage *storage)
{
	TRY(recover(hal));
	const cl_host_key *key = find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	*type = (cl_key_type)key->type;
	*storage = (cl_key_storage)key->storage;
	return CL_OK;
}

/* The order of P-256, less one. */
static const uint8_t P256_N_MINUS_1[P256_SCALAR_SIZE] = {
	0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x50};

/*
 * The Python VM's generation: random bytes for AES and HMAC; for P-256, d = 1 + (40 random bytes mod (n - 1)).
 * The generator runs before the capacity check, as in the Python VM.
 */
cl_status cl_hal_key_generate(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage)
{
	TRY(recover(hal));
	uint8_t material[SCALAR_SOURCE_SIZE];
	uint32_t length = type == CL_KEY_AES128 ? AES128_KEY_SIZE : KEY_SIZE;
	cl_status status;
	if (type == CL_KEY_EC_P256_PRIVATE) {
		status = generate(hal, material, SCALAR_SOURCE_SIZE);
		if (status != CL_OK) {
			return status;
		}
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
		if (error != 0) {
			return CL_FATAL;
		}
	} else {
		status = generate(hal, material, length);
		if (status != CL_OK) {
			return status;
		}
	}
	status = add_key(hal, id, type, storage, material, length);
	memset(material, 0, sizeof material);
	return status;
}

cl_status cl_hal_key_import(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const cl_in *material)
{
	TRY(recover(hal));
	IN(bytes, material, 0);
	if (type == CL_KEY_EC_P256_PRIVATE || type == CL_KEY_EC_P256_PUBLIC) {
		/* A valid scalar or point. */
		psa_key_id_t key;
		if (import_key((uint8_t)type, bytes, material->len, ECDSA_SHA256, PSA_KEY_USAGE_VERIFY_HASH, &key) !=
		    PSA_SUCCESS) {
			return CL_ERR_MALFORMED;
		}
		psa_destroy_key(key);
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
	if (import_key(key->type, key->material, key->material_length, ECDSA_SHA256, 0, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status = psa_export_public_key(id, destination, P256_POINT_SIZE, &length);
	psa_destroy_key(id);
	return status == PSA_SUCCESS && length == P256_POINT_SIZE ? CL_OK : CL_FATAL;
}

cl_status cl_hal_key_export_public(cl_hal *hal, uint32_t id, const cl_out *out, uint32_t *written)
{
	const cl_host_key *key = find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	cl_status status = export_point(key, hal->result);
	return status != CL_OK ? status : write_result(out, hal->result, P256_POINT_SIZE, written);
}

cl_status cl_hal_key_delete(cl_hal *hal, uint32_t id)
{
	TRY(recover(hal));
	cl_host_key *key = find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (key->storage == CL_STORAGE_PERSISTENT && hal->uses_journal) {
		cl_host_key was = *key;
		memset(key, 0, sizeof *key);
		cl_status status = save_persistent_key(hal, (unsigned)(key - hal->persistent_keys));
		if (status != CL_OK) {
			*key = was;
		}
		return status;
	}
	if (key->storage == CL_STORAGE_PERSISTENT && !hal->in_transaction && cuts_power(hal)) {
		return CL_FATAL;
	}
	memset(key, 0, sizeof *key);
	return CL_OK;
}

/* Volatile: every volatile and command key (the session's end). Command: the command keys (BP-14). */
cl_status cl_hal_keys_drop(cl_hal *hal, cl_key_storage storage)
{
	TRY(recover(hal));
	for (unsigned i = 0; i < CL_HOST_VOLATILE_KEYS; i++) {
		if (storage == CL_STORAGE_VOLATILE || hal->volatile_keys[i].storage == storage) {
			memset(&hal->volatile_keys[i], 0, sizeof hal->volatile_keys[i]);
		}
	}
	return CL_OK;
}

cl_status cl_hal_digest(cl_hal *hal, cl_digest_alg alg, const cl_in *data, const cl_out *out, uint32_t *written)
{
	(void)alg;
	IN(bytes, data, 0);
	size_t length = 0;
	if (psa_hash_compute(PSA_ALG_SHA_256, bytes, data->len, hal->result, SHA256_SIZE, &length) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, SHA256_SIZE, written);
}

cl_status cl_hal_mac(cl_hal *hal, uint32_t key, cl_mac_alg alg, const cl_in *data, const cl_out *out, uint32_t *written)
{
	(void)alg;
	const cl_host_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(bytes, data, 0);
	psa_key_id_t id;
	size_t length = 0;
	if (import_key(found->type, found->material, found->material_length, HMAC_SHA256, PSA_KEY_USAGE_SIGN_MESSAGE,
		       &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status = psa_mac_compute(id, HMAC_SHA256, bytes, data->len, hal->result, SHA256_SIZE, &length);
	psa_destroy_key(id);
	return status != PSA_SUCCESS ? CL_FATAL : write_result(out, hal->result, SHA256_SIZE, written);
}

static cl_status sign(cl_hal *hal, uint32_t key, bool hashed, const cl_in *input, const cl_out *out, uint32_t *written)
{
	const cl_host_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(bytes, input, 0);
	psa_key_id_t id;
	size_t length = 0;
	psa_status_t status;
	if (import_key(found->type, found->material, found->material_length, ECDSA_SHA256,
		       hashed ? PSA_KEY_USAGE_SIGN_HASH : PSA_KEY_USAGE_SIGN_MESSAGE, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	if (hashed) {
		status = psa_sign_hash(id, ECDSA_SHA256, bytes, input->len, hal->result, ECDSA_SIGNATURE_SIZE, &length);
	} else {
		status = psa_sign_message(id, ECDSA_SHA256, bytes, input->len, hal->result, ECDSA_SIGNATURE_SIZE,
					  &length);
	}
	psa_destroy_key(id);
	return status != PSA_SUCCESS || length != ECDSA_SIGNATURE_SIZE
		       ? CL_FATAL
		       : write_result(out, hal->result, ECDSA_SIGNATURE_SIZE, written);
}

/* An invalid signature, of any length, verifies as false: never an error (BP-29). */
static cl_status verify(cl_hal *hal, const cl_host_key *key, bool hashed, const uint8_t *data, uint32_t length,
			const cl_in *signature, bool *valid)
{
	*valid = false;
	IN(signature_bytes, signature, 1);
	if (signature->len != ECDSA_SIGNATURE_SIZE) {
		return CL_OK;
	}
	psa_key_id_t id;
	if (import_key(key->type, key->material, key->material_length, ECDSA_SHA256,
		       hashed ? PSA_KEY_USAGE_VERIFY_HASH : PSA_KEY_USAGE_VERIFY_MESSAGE, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status;
	if (hashed) {
		status = psa_verify_hash(id, ECDSA_SHA256, data, length, signature_bytes, ECDSA_SIGNATURE_SIZE);
	} else {
		status = psa_verify_message(id, ECDSA_SHA256, data, length, signature_bytes, ECDSA_SIGNATURE_SIZE);
	}
	psa_destroy_key(id);
	if (status == PSA_SUCCESS) {
		*valid = true;
		return CL_OK;
	}
	return (status == PSA_ERROR_INVALID_SIGNATURE || status == PSA_ERROR_INVALID_ARGUMENT) ? CL_OK : CL_FATAL;
}

cl_status cl_hal_sign(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *message, const cl_out *out,
		      uint32_t *written)
{
	(void)alg;
	return sign(hal, key, false, message, out, written);
}

cl_status cl_hal_sign_digest(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *digest, const cl_out *out,
			     uint32_t *written)
{
	(void)alg;
	return sign(hal, key, true, digest, out, written);
}

cl_status cl_hal_verify(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *message, const cl_in *signature,
			bool *valid)
{
	(void)alg;
	const cl_host_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(bytes, message, 0);
	return verify(hal, found, false, bytes, message->len, signature, valid);
}

cl_status cl_hal_verify_digest(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *digest, const cl_in *signature,
			       bool *valid)
{
	(void)alg;
	const cl_host_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(bytes, digest, 0);
	return verify(hal, found, true, bytes, digest->len, signature, valid);
}

cl_status cl_hal_agree(cl_hal *hal, uint32_t key, const cl_in *peer, const cl_out *out, uint32_t *written)
{
	const cl_host_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(point, peer, 0);
	if (peer->len != P256_POINT_SIZE || point[0] != UNCOMPRESSED_POINT) {
		return CL_ERR_MALFORMED;
	}
	psa_key_id_t id;
	size_t length = 0;
	if (import_key(found->type, found->material, found->material_length, PSA_ALG_ECDH, PSA_KEY_USAGE_DERIVE, &id) !=
	    PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status =
		psa_raw_key_agreement(PSA_ALG_ECDH, id, point, P256_POINT_SIZE, hal->result, ECDH_SECRET_SIZE, &length);
	psa_destroy_key(id);
	if (status == PSA_ERROR_INVALID_ARGUMENT) {
		/* Not on the curve. */
		return CL_ERR_MALFORMED;
	}
	return status != PSA_SUCCESS || length != ECDH_SECRET_SIZE
		       ? CL_FATAL
		       : write_result(out, hal->result, ECDH_SECRET_SIZE, written);
}

cl_status cl_hal_derive(cl_hal *hal, cl_kdf_alg alg, const cl_in *secret, const cl_in *salt, const cl_in *info,
			uint32_t length, const cl_out *out, uint32_t *written)
{
	(void)alg;
	IN(secret_bytes, secret, 0);
	IN(salt_bytes, salt, 1);
	IN(info_bytes, info, 2);
	if (length > HKDF_MAX_LENGTH) {
		return CL_ERR_MALFORMED;
	}
	if (mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), salt_bytes, salt->len, secret_bytes, secret->len,
			 info_bytes, info->len, hal->result, length) != 0) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, length, written);
}

cl_status cl_hal_cipher(cl_hal *hal, uint32_t key, cl_cipher_alg alg, cl_direction direction, const cl_in *iv,
			const cl_in *input, const cl_out *out, uint32_t *written)
{
	(void)alg;
	const cl_host_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(iv_bytes, iv, 0);
	IN(bytes, input, 1);
	if (iv->len != AES_BLOCK_SIZE || input->len % AES_BLOCK_SIZE != 0) {
		return CL_ERR_MALFORMED;
	}
	if (input->len > CL_HOST_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
	psa_key_id_t id;
	size_t updated = 0;
	size_t finished = 0;
	if (import_key(found->type, found->material, found->material_length, PSA_ALG_CBC_NO_PADDING,
		       PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_cipher_operation_t operation = PSA_CIPHER_OPERATION_INIT;
	psa_status_t status = direction == CL_ENCRYPT
				      ? psa_cipher_encrypt_setup(&operation, id, PSA_ALG_CBC_NO_PADDING)
				      : psa_cipher_decrypt_setup(&operation, id, PSA_ALG_CBC_NO_PADDING);
	if (status == PSA_SUCCESS) {
		status = psa_cipher_set_iv(&operation, iv_bytes, AES_BLOCK_SIZE);
	}
	if (status == PSA_SUCCESS) {
		status = psa_cipher_update(&operation, bytes, input->len, hal->result, CL_HOST_SCRATCH, &updated);
	}
	if (status == PSA_SUCCESS) {
		status = psa_cipher_finish(&operation, hal->result + updated, CL_HOST_SCRATCH - updated, &finished);
	}
	psa_cipher_abort(&operation);
	psa_destroy_key(id);
	if (status != PSA_SUCCESS || updated + finished != input->len) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, input->len, written);
}

cl_status cl_hal_aead(cl_hal *hal, uint32_t key, cl_aead_alg alg, cl_direction direction, const cl_in *nonce,
		      const cl_in *aad, const cl_in *input, const cl_out *out, uint32_t *written)
{
	(void)alg;
	const cl_host_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (nonce->len != GCM_NONCE_SIZE || (direction == CL_DECRYPT && input->len < GCM_TAG_SIZE)) {
		return CL_ERR_MALFORMED;
	}
	uint32_t result_length = direction == CL_ENCRYPT ? input->len + GCM_TAG_SIZE : input->len - GCM_TAG_SIZE;
	if (result_length > out->cap || result_length > CL_HOST_SCRATCH) {
		/* Before the tag is checked (BP-8). */
		return CL_ERR_CAPACITY;
	}
	IN(nonce_bytes, nonce, 0);
	IN(aad_bytes, aad, 1);
	IN(bytes, input, 2);
	psa_key_id_t id;
	size_t length = 0;
	if (import_key(found->type, found->material, found->material_length, PSA_ALG_GCM,
		       PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT, &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	psa_status_t status;
	if (direction == CL_ENCRYPT) {
		status = psa_aead_encrypt(id, PSA_ALG_GCM, nonce_bytes, GCM_NONCE_SIZE, aad_bytes, aad->len, bytes,
					  input->len, hal->result, CL_HOST_SCRATCH, &length);
	} else {
		status = psa_aead_decrypt(id, PSA_ALG_GCM, nonce_bytes, GCM_NONCE_SIZE, aad_bytes, aad->len, bytes,
					  input->len, hal->result, CL_HOST_SCRATCH, &length);
	}
	psa_destroy_key(id);
	if (status == PSA_ERROR_INVALID_SIGNATURE) {
		/* Nothing is written (HAL-8). */
		return CL_ERR_AUTH_FAILED;
	}
	if (status != PSA_SUCCESS || length != result_length) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, result_length, written);
}

/* A multi-part operation, in the VM's context for it (HAL-26, HAL-27). */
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
	const cl_host_key *key = find_key_by_serial(hal, operation->serial);
	*gone = key == NULL;
	return key;
}

cl_status cl_hal_op_begin(cl_hal *hal, void *ctx, cl_op_purpose purpose, uint32_t key, unsigned alg)
{
	(void)alg;
	host_operation *operation = (host_operation *)ctx;
	/* All zeros is a valid initial PSA operation. */
	memset(operation, 0, sizeof *operation);
	operation->purpose = (uint8_t)purpose;
	if (purpose == CL_OP_DIGEST) {
		return psa_hash_setup(&operation->state.hash, PSA_ALG_SHA_256) == PSA_SUCCESS ? CL_OK : CL_FATAL;
	}
	const cl_host_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	operation->serial = found->serial;
	if (purpose != CL_OP_MAC) {
		return psa_hash_setup(&operation->state.hash, PSA_ALG_SHA_256) == PSA_SUCCESS ? CL_OK : CL_FATAL;
	}
	psa_key_id_t id;
	if (import_key(found->type, found->material, found->material_length, HMAC_SHA256, PSA_KEY_USAGE_SIGN_MESSAGE,
		       &id) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	/* The operation keeps what it needs of the key. */
	psa_status_t status = psa_mac_sign_setup(&operation->state.mac, id, HMAC_SHA256);
	psa_destroy_key(id);
	return status == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

cl_status cl_hal_op_update(cl_hal *hal, void *ctx, const cl_in *data)
{
	host_operation *operation = (host_operation *)ctx;
	bool gone;
	(void)operation_key(hal, operation, &gone);
	if (gone) {
		return CL_ERR_INVALID_STATE;
	}
	IN(bytes, data, 0);
	psa_status_t status = operation->purpose == CL_OP_MAC
				      ? psa_mac_update(&operation->state.mac, bytes, data->len)
				      : psa_hash_update(&operation->state.hash, bytes, data->len);
	return status == PSA_SUCCESS ? CL_OK : CL_FATAL;
}

cl_status cl_hal_op_abort(cl_hal *hal, void *ctx)
{
	(void)hal;
	host_operation *operation = (host_operation *)ctx;
	if (operation->purpose == CL_OP_MAC) {
		psa_mac_abort(&operation->state.mac);
	} else {
		psa_hash_abort(&operation->state.hash);
	}
	memset(operation, 0, sizeof *operation);
	return CL_OK;
}

cl_status cl_hal_op_finish(cl_hal *hal, void *ctx, const cl_out *out, uint32_t *written)
{
	host_operation *operation = (host_operation *)ctx;
	bool gone;
	const cl_host_key *key = operation_key(hal, operation, &gone);
	if (gone || operation->purpose == CL_OP_VERIFY) {
		return CL_ERR_INVALID_STATE;
	}
	uint32_t size = operation->purpose == CL_OP_SIGN ? ECDSA_SIGNATURE_SIZE : SHA256_SIZE;
	if (out->cap < size) {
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
		uint8_t hash[SHA256_SIZE];
		psa_key_id_t id = 0;
		status = psa_hash_finish(&operation->state.hash, hash, SHA256_SIZE, &length);
		if (status == PSA_SUCCESS) {
			status = import_key(key->type, key->material, key->material_length, ECDSA_SHA256,
					    PSA_KEY_USAGE_SIGN_HASH, &id);
		}
		if (status == PSA_SUCCESS) {
			status = psa_sign_hash(id, ECDSA_SHA256, hash, SHA256_SIZE, hal->result, ECDSA_SIGNATURE_SIZE,
					       &length);
			psa_destroy_key(id);
		}
	}
	(void)cl_hal_op_abort(hal, ctx);
	if (status != PSA_SUCCESS || length != size) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, size, written);
}

cl_status cl_hal_op_finish_verify(cl_hal *hal, void *ctx, const cl_in *signature, bool *valid)
{
	host_operation *operation = (host_operation *)ctx;
	bool gone;
	const cl_host_key *key = operation_key(hal, operation, &gone);
	*valid = false;
	if (gone || operation->purpose != CL_OP_VERIFY) {
		return CL_ERR_INVALID_STATE;
	}
	uint8_t hash[SHA256_SIZE];
	size_t length = 0;
	if (psa_hash_finish(&operation->state.hash, hash, SHA256_SIZE, &length) != PSA_SUCCESS) {
		(void)cl_hal_op_abort(hal, ctx);
		return CL_FATAL;
	}
	(void)cl_hal_op_abort(hal, ctx);
	return verify(hal, key, true, hash, SHA256_SIZE, signature, valid);
}

cl_status cl_hal_random(cl_hal *hal, const cl_out *out)
{
	if (out->cap > CL_HOST_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
	cl_status status = generate(hal, hal->result, out->cap);
	return status != CL_OK ? status : write_result(out, hal->result, out->cap, NULL);
}

cl_status cl_hal_test_seed(cl_hal *hal, const uint8_t *seed, uint32_t len)
{
	if (len > sizeof hal->seed) {
		return CL_ERR_CAPACITY;
	}
	memcpy(hal->seed, seed, len);
	hal->seed_length = len;
	hal->counter = 0;
	return CL_OK;
}

cl_status cl_hal_test_interrupt_commit(cl_hal *hal, uint32_t n)
{
	hal->cut_at_commit = n;
	return CL_OK;
}

/* The index of the resource id, or CL_HOST_RESOURCES. */
static unsigned find_resource(cl_hal *hal, uint32_t id)
{
	for (unsigned i = 0; i < CL_HOST_RESOURCES; i++) {
		if (hal->resources[i].used && hal->resources[i].id == id) {
			return i;
		}
	}
	return CL_HOST_RESOURCES;
}

cl_status cl_hal_test_resource_create(cl_hal *hal, uint32_t id, uint32_t kind)
{
	if (find_resource(hal, id) < CL_HOST_RESOURCES) {
		return CL_ERR_ALREADY_EXISTS;
	}
	for (unsigned i = 0; i < CL_HOST_RESOURCES; i++) {
		if (!hal->resources[i].used) {
			hal->resources[i].used = true;
			hal->resources[i].id = id;
			hal->resources[i].kind = kind;
			hal->resources[i].value = 0;
			return CL_OK;
		}
	}
	return CL_ERR_CAPACITY;
}

cl_status cl_hal_test_resource_get(cl_hal *hal, uint32_t id, uint32_t *kind, uint32_t *value)
{
	unsigned i = find_resource(hal, id);
	if (i == CL_HOST_RESOURCES) {
		return CL_ERR_NOT_FOUND;
	}
	*kind = hal->resources[i].kind;
	*value = hal->resources[i].value;
	return CL_OK;
}

cl_status cl_hal_test_resource_set(cl_hal *hal, uint32_t id, uint32_t value)
{
	unsigned i = find_resource(hal, id);
	if (i == CL_HOST_RESOURCES) {
		return CL_ERR_NOT_FOUND;
	}
	hal->resources[i].value = value;
	return CL_OK;
}

cl_status cl_hal_test_resource_delete(cl_hal *hal, uint32_t id)
{
	unsigned i = find_resource(hal, id);
	if (i == CL_HOST_RESOURCES) {
		return CL_ERR_NOT_FOUND;
	}
	memset(&hal->resources[i], 0, sizeof hal->resources[i]);
	return CL_OK;
}
