/*
 * hal_tfm.c - the HAL of the CARDLANG partition on TF-M (hal_tfm.h).
 *
 * It follows the host HAL (vm/c/hal-host/hal_host.c) wherever the two can agree, so that vm/c/test/hal_check.c gives
 * the same report on both. Every function computes its result into the HAL's own memory first, and checks the
 * output's capacity last (HAL-8, HAL-10, HAL-13).
 */
#include <limits.h>
#include <string.h>

#include "cardlang_tfm.h"
#include "hal_tfm.h"
#include "psa/client.h"
#include "psa_manifest/sid.h"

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

/* The flash's program unit and erased value, and the journal's geometry on it, as the host HAL's (JNL-29). */
#define FLASH_PROGRAM_UNIT         8u
#define FLASH_ERASED               0xFFu
#define LOG_SECTORS                8u
#define SPARE_SECTORS              1u
#define STAGING_SIZE               256u
#define INDEX_ENTRIES              128u
#define ALLOWANCE                  64u
/* What a sector holds of a page: all but its header and its two confirmations, in 8-byte units. */
#define PAGE_HEADER                32u
#define CONFIRMATIONS              16u
/* Each application has two journal partitions: its data, then its key map and install record. */
#define PARTITIONS_PER_APPLICATION 2u

/* The requests to CARDLANG_FLASH: an address and a length, an address, or a sector. */
#define FLASH_READ_REQUEST    8u
#define FLASH_ADDRESS_REQUEST 4u
/* Its answer to CARDLANG_FLASH_INFO: the sector size, the region's sectors, and the program unit. */
enum {
	INFO_SECTOR_SIZE = 0,
	INFO_REGION_SECTORS = 4,
	INFO_PROGRAM_UNIT = 8,
	INFO_SIZE = 12
};

/* A key map entry (JNL-26): the identifier, the backend slot, the type, and whether it's used. */
enum {
	ENTRY_ID = 0,
	ENTRY_SLOT = 4,
	ENTRY_TYPE = 5,
	ENTRY_USED = 6
};
/* The install record: its state, then the identity. */
enum {
	RECORD_STATE = 0,
	RECORD_IDENTITY = 8
};
#define INSTALLED 1u

#define MAP_SIZE  (CL_TFM_PERSISTENT_KEYS * CL_TFM_MAP_ENTRY)
/* The second journal partition: the key map, then the install record. */
#define META_SIZE (MAP_SIZE + CL_TFM_RECORD)

static uint32_t minimum(uint32_t first, uint32_t second)
{
	return first < second ? first : second;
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

/* The flash, through CARDLANG_FLASH. */

static int flash_read(void *context, uint32_t address, uint8_t *destination, uint32_t length)
{
	uint8_t request[FLASH_READ_REQUEST];
	(void)context;
	put_le32(request, address);
	put_le32(request + FLASH_ADDRESS_REQUEST, length);
	psa_invec in[1] = {{request, sizeof request}};
	psa_outvec out[1] = {{destination, length}};
	return psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_READ, in, 1, out, 1) == PSA_SUCCESS ? 0 : 1;
}

/*
 * A commit program is a commit record or a self-committing segment (JNL-9): the test hook cuts the power there,
 * before any of it reaches the flash, as the host HAL does.
 */
static int flash_program(void *context, uint32_t address, const uint8_t *source, uint32_t length)
{
	cl_tfm_store *store = (cl_tfm_store *)context;
	uint8_t request[FLASH_ADDRESS_REQUEST];
	bool commits =
		length >= RECORD_HEAD_BYTES &&
		(source[0] == COMMIT_RECORD || (source[0] == SEGMENT_RECORD && (source[1] & SEGMENT_COMMITS) != 0));
	if (commits && store->cut_at_commit != 0) {
		store->cut_at_commit--;
		if (store->cut_at_commit == 0) {
			store->is_down = true;
			return 1;
		}
	}
	put_le32(request, address);
	psa_invec in[2] = {{request, sizeof request}, {source, length}};
	return psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_PROGRAM, in, 2, NULL, 0) == PSA_SUCCESS ? 0 : 1;
}

static int flash_erase(void *context, uint32_t sector)
{
	uint8_t request[FLASH_ADDRESS_REQUEST];
	(void)context;
	put_le32(request, sector);
	psa_invec in[1] = {{request, sizeof request}};
	return psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_ERASE, in, 1, NULL, 0) == PSA_SUCCESS ? 0 : 1;
}

static cl_status region_info(cl_tfm_store *store, uint32_t *sector_size, uint32_t *program_unit)
{
	uint8_t info[INFO_SIZE];
	psa_outvec out[1] = {{info, sizeof info}};
	if (psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_INFO, NULL, 0, out, 1) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	*sector_size = get_le32(info + INFO_SECTOR_SIZE);
	store->region_sectors = get_le32(info + INFO_REGION_SECTORS);
	*program_unit = get_le32(info + INFO_PROGRAM_UNIT);
	return CL_OK;
}

/* The store. */

/* A journal status as a HAL status. Anything but these stops the flash. */
static cl_status journal_status(cl_tfm_store *store, cl_journal_status status)
{
	switch (status) {
	case CL_JOURNAL_OK:
		return CL_OK;
	case CL_JOURNAL_TXN_CAPACITY:
		return CL_TXN_CAPACITY;
	case CL_JOURNAL_COMMIT_FAILED:
		return CL_COMMIT_FAILED;
	default:
		store->is_down = true;
		return CL_FATAL;
	}
}

cl_status cl_tfm_store_erase(cl_tfm_store *st)
{
	uint32_t sector_size;
	uint32_t program_unit;
	TRY(region_info(st, &sector_size, &program_unit));
	for (uint32_t sector = 0; sector < st->region_sectors; sector++) {
		if (flash_erase(st, sector) != 0) {
			return CL_FATAL;
		}
	}
	return CL_OK;
}

/*
 * The journal's geometry: 8-byte program units, 8 log sectors and one spare, a 256-byte staging buffer, as the host
 * HAL's (JNL-29). The journal takes the first sectors of the region it needs.
 */
cl_status cl_tfm_store_open(cl_tfm_store *st, const uint32_t *sizes, uint32_t apps)
{
	uint32_t sector_size;
	uint32_t program_unit;
	uint32_t total = 0;
	memset(st, 0, sizeof *st);
	if (apps == 0 || apps > CL_TFM_APPS || PARTITIONS_PER_APPLICATION * apps > CL_JOURNAL_MAX_PARTS) {
		return CL_FATAL;
	}
	TRY(region_info(st, &sector_size, &program_unit));
	if (program_unit == 0 || FLASH_PROGRAM_UNIT % program_unit != 0) {
		return CL_FATAL;
	}
	st->application_count = apps;
	st->layout.partition_count = PARTITIONS_PER_APPLICATION * apps;
	for (uint32_t application = 0; application < apps; application++) {
		uint32_t data = PARTITIONS_PER_APPLICATION * application;
		st->layout.partition_sizes[data] = sizes[application] != 0 ? sizes[application] : 1u;
		st->layout.partition_sizes[data + 1u] = META_SIZE;
		total += st->layout.partition_sizes[data] + META_SIZE;
	}
	st->layout.log_sectors = LOG_SECTORS;
	st->layout.spares = SPARE_SECTORS;
	st->layout.staging_size = STAGING_SIZE;
	st->layout.index_entries = INDEX_ENTRIES;
	st->layout.allowance = ALLOWANCE;
	st->layout.capacity = 0;
	uint32_t page = sector_size - PAGE_HEADER - CONFIRMATIONS;
	st->flash.sector_size = sector_size;
	st->flash.program_unit = FLASH_PROGRAM_UNIT;
	st->flash.erase_value = FLASH_ERASED;
	st->flash.sector_count = (total + page - 1u) / page + st->layout.spares + st->layout.log_sectors;
	if (st->flash.sector_count > st->region_sectors) {
		return CL_FATAL;
	}
	st->flash.read = flash_read;
	st->flash.program = flash_program;
	st->flash.erase = flash_erase;
	st->flash.ctx = st;
	st->generation = 1;
	return journal_status(st, cl_journal_open(&st->journal, &st->flash, &st->layout));
}

void cl_tfm_hal_wipe(cl_hal *hal)
{
	memset(hal->inputs, 0, sizeof hal->inputs);
	memset(hal->chunk, 0, sizeof hal->chunk);
	memset(hal->result, 0, sizeof hal->result);
}

void cl_tfm_store_restart(cl_tfm_store *st)
{
	st->is_down = true;
}

/* The journal partitions of the HAL's application: its data, and its key map with its install record. */
static uint32_t data_partition(const cl_hal *hal)
{
	return PARTITIONS_PER_APPLICATION * hal->application;
}

static uint32_t key_map_partition(const cl_hal *hal)
{
	return PARTITIONS_PER_APPLICATION * hal->application + 1u;
}

/* The key map (JNL-26). */

static psa_key_id_t backend_id(const cl_hal *hal, uint32_t slot)
{
	return (psa_key_id_t)(CL_TFM_KEY_BASE + hal->application * CL_TFM_SLOTS + slot);
}

/* Destroys every backend key of the application that the committed key map doesn't name. */
static void sweep(cl_hal *hal)
{
	for (uint32_t slot = 0; slot < CL_TFM_SLOTS; slot++) {
		if (!hal->committed_slots[slot]) {
			/* There may be no such key. */
			(void)psa_destroy_key(backend_id(hal, slot));
		}
	}
}

/* The key map as committed: the persistent keys, the committed slots, then the sweep. */
static cl_status load_key_map(cl_hal *hal)
{
	uint8_t map[MAP_SIZE];
	TRY(journal_status(hal->store,
			   cl_journal_read(&hal->store->journal, key_map_partition(hal), 0, map, MAP_SIZE)));
	memset(hal->persistent_keys, 0, sizeof hal->persistent_keys);
	memset(hal->committed_slots, 0, sizeof hal->committed_slots);
	for (uint32_t i = 0; i < CL_TFM_PERSISTENT_KEYS; i++) {
		const uint8_t *entry = map + i * CL_TFM_MAP_ENTRY;
		if (entry[ENTRY_USED] != 1 || entry[ENTRY_SLOT] >= CL_TFM_SLOTS) {
			continue;
		}
		cl_tfm_key *key = &hal->persistent_keys[i];
		key->used = true;
		key->id = get_le32(entry + ENTRY_ID);
		key->backend_slot = entry[ENTRY_SLOT];
		key->type = entry[ENTRY_TYPE];
		key->storage = CL_STORAGE_PERSISTENT;
		key->backend_id = backend_id(hal, key->backend_slot);
		hal->last_serial++;
		key->serial = hal->last_serial;
		hal->committed_slots[key->backend_slot] = true;
	}
	sweep(hal);
	return CL_OK;
}

/* Persistent key entry i into the key map: one update, which joins the open transaction or commits on its own. */
static cl_status save_entry(cl_hal *hal, uint32_t i)
{
	cl_tfm_store *store = hal->store;
	const cl_tfm_key *key = &hal->persistent_keys[i];
	uint8_t entry[CL_TFM_MAP_ENTRY] = {0};
	uint32_t partition = key_map_partition(hal);
	uint32_t offset = i * CL_TFM_MAP_ENTRY;
	if (key->used) {
		put_le32(entry + ENTRY_ID, key->id);
		entry[ENTRY_SLOT] = key->backend_slot;
		entry[ENTRY_TYPE] = key->type;
		entry[ENTRY_USED] = 1;
	}
	cl_status status =
		journal_status(store, cl_journal_update_begin(&store->journal, partition, offset, CL_TFM_MAP_ENTRY));
	if (status == CL_OK) {
		status = journal_status(store,
					cl_journal_update_write(&store->journal, offset, entry, CL_TFM_MAP_ENTRY));
	}
	if (status == CL_OK) {
		return journal_status(store, cl_journal_update_end(&store->journal));
	}
	if (!store->is_down) {
		/* The update's own failure is the outcome. */
		(void)cl_journal_update_abort(&store->journal);
	}
	return status;
}

static void drop_volatile_keys(cl_hal *hal)
{
	for (uint32_t i = 0; i < CL_TFM_VOLATILE_KEYS; i++) {
		if (hal->volatile_keys[i].used) {
			(void)psa_destroy_key(hal->volatile_keys[i].backend_id);
		}
		memset(&hal->volatile_keys[i], 0, sizeof hal->volatile_keys[i]);
	}
}

cl_status cl_tfm_hal_init(cl_hal *hal, cl_tfm_store *st, uint32_t app)
{
	memset(hal, 0, sizeof *hal);
	if (app >= st->application_count) {
		return CL_FATAL;
	}
	hal->store = st;
	hal->application = app;
	hal->partition_size = st->layout.partition_sizes[PARTITIONS_PER_APPLICATION * app];
	hal->generation = st->generation;
#ifdef CL_TFM_TEST_HOOKS
	/* The Python VM's default seed. */
	static const char seed[] = "cardlang-test-drbg";
	memcpy(hal->seed, seed, sizeof seed - 1);
	hal->seed_length = (uint32_t)(sizeof seed - 1);
#endif
	return load_key_map(hal);
}

/* After a power cut the device starts again: the journal recovers, and what was in RAM is gone (HAL-6, VEX-43). */
static cl_status recover(cl_hal *hal)
{
	cl_tfm_store *store = hal->store;
	if (store->is_down) {
		store->is_down = false;
		TRY(journal_status(store, cl_journal_open(&store->journal, &store->flash, &store->layout)));
		store->generation++;
	}
	if (hal->generation == store->generation) {
		return CL_OK;
	}
	hal->generation = store->generation;
	hal->in_transaction = false;
	hal->update.is_open = false;
	drop_volatile_keys(hal);
	return load_key_map(hal);
}

cl_status cl_tfm_hal_clear(cl_hal *hal)
{
	cl_tfm_store *store = hal->store;
	uint32_t data = data_partition(hal);
	uint32_t step = minimum(CL_TFM_CHUNK, cl_journal_atomic_capacity(&store->journal));
	TRY(recover(hal));
	if (hal->in_transaction || hal->update.is_open || step == 0) {
		return CL_FATAL;
	}
	memset(hal->chunk, 0, sizeof hal->chunk);
	/* First: not installed, and no keys. */
	TRY(journal_status(store, cl_journal_update_begin(&store->journal, data + 1u, 0, META_SIZE)));
	TRY(journal_status(store, cl_journal_update_write(&store->journal, 0, hal->chunk, META_SIZE)));
	TRY(journal_status(store, cl_journal_update_end(&store->journal)));
	for (uint32_t offset = 0; offset < hal->partition_size; offset += step) {
		uint32_t length = minimum(hal->partition_size - offset, step);
		TRY(journal_status(store, cl_journal_update_begin(&store->journal, data, offset, length)));
		TRY(journal_status(store, cl_journal_update_write(&store->journal, offset, hal->chunk, length)));
		TRY(journal_status(store, cl_journal_update_end(&store->journal)));
	}
	drop_volatile_keys(hal);
	/* No keys: the sweep destroys them all. */
	return load_key_map(hal);
}

/* The install record. */

cl_status cl_tfm_install_read(cl_hal *hal, bool *installed, uint8_t identity[CL_TFM_IDENTITY])
{
	uint8_t record[CL_TFM_RECORD];
	TRY(recover(hal));
	TRY(journal_status(hal->store, cl_journal_read(&hal->store->journal, key_map_partition(hal), MAP_SIZE, record,
						       sizeof record)));
	if (record[RECORD_STATE] > INSTALLED) {
		return CL_FATAL;
	}
	*installed = record[RECORD_STATE] == INSTALLED;
	memcpy(identity, record + RECORD_IDENTITY, CL_TFM_IDENTITY);
	return CL_OK;
}

cl_status cl_tfm_install_write(cl_hal *hal, const uint8_t identity[CL_TFM_IDENTITY])
{
	cl_tfm_store *store = hal->store;
	uint8_t record[CL_TFM_RECORD] = {INSTALLED};
	TRY(recover(hal));
	if (hal->in_transaction || hal->update.is_open) {
		return CL_FATAL;
	}
	memcpy(record + RECORD_IDENTITY, identity, CL_TFM_IDENTITY);
	TRY(journal_status(store,
			   cl_journal_update_begin(&store->journal, key_map_partition(hal), MAP_SIZE, sizeof record)));
	TRY(journal_status(store, cl_journal_update_write(&store->journal, MAP_SIZE, record, sizeof record)));
	return journal_status(store, cl_journal_update_end(&store->journal));
}

/* Storage (HAL-15 to HAL-20). */

uint32_t cl_hal_storage_size(cl_hal *hal)
{
	return hal->partition_size;
}

uint32_t cl_hal_atomic_capacity(cl_hal *hal)
{
	return cl_journal_atomic_capacity(&hal->store->journal);
}

cl_status cl_hal_read(cl_hal *hal, uint32_t off, uint8_t *dst, uint32_t n)
{
	TRY(recover(hal));
	if (off > hal->partition_size || n > hal->partition_size - off) {
		return CL_FATAL;
	}
	return journal_status(hal->store, cl_journal_read(&hal->store->journal, data_partition(hal), off, dst, n));
}

cl_status cl_hal_update_begin(cl_hal *hal, uint32_t off, uint32_t len)
{
	TRY(recover(hal));
	if (hal->update.is_open || off > hal->partition_size || len > hal->partition_size - off) {
		return CL_FATAL;
	}
	if (len > cl_hal_atomic_capacity(hal)) {
		return CL_TXN_CAPACITY;
	}
	TRY(journal_status(hal->store, cl_journal_update_begin(&hal->store->journal, data_partition(hal), off, len)));
	hal->update.is_open = true;
	hal->update.offset = off;
	hal->update.length = len;
	return CL_OK;
}

cl_status cl_hal_update_write(cl_hal *hal, uint32_t off, const uint8_t *src, uint32_t n)
{
	if (!hal->update.is_open || off < hal->update.offset || n > hal->update.length - (off - hal->update.offset)) {
		return CL_FATAL;
	}
	return journal_status(hal->store, cl_journal_update_write(&hal->store->journal, off, src, n));
}

cl_status cl_hal_update_end(cl_hal *hal)
{
	if (!hal->update.is_open) {
		return CL_FATAL;
	}
	hal->update.is_open = false;
	return journal_status(hal->store, cl_journal_update_end(&hal->store->journal));
}

cl_status cl_hal_update_abort(cl_hal *hal)
{
	if (hal->update.is_open && !hal->store->is_down) {
		/* An abort can't fail in a way the caller could act on. */
		(void)cl_journal_update_abort(&hal->store->journal);
	}
	hal->update.is_open = false;
	return CL_OK;
}

/*
 * The source is read in chunks while the update is open: an open update is invisible to reads (HAL-20), so the
 * chunks are the whole source as it was (HAL-18).
 */
cl_status cl_hal_copy(cl_hal *hal, uint32_t dst_off, uint32_t src_off, uint32_t n)
{
	TRY(recover(hal));
	if (src_off > hal->partition_size || n > hal->partition_size - src_off) {
		return CL_FATAL;
	}
	TRY(cl_hal_update_begin(hal, dst_off, n));
	for (uint32_t done = 0; done < n;) {
		uint32_t length = minimum(n - done, CL_TFM_CHUNK);
		cl_status status = journal_status(hal->store, cl_journal_read(&hal->store->journal, data_partition(hal),
									      src_off + done, hal->chunk, length));
		if (status == CL_OK) {
			status =
				journal_status(hal->store, cl_journal_update_write(&hal->store->journal, dst_off + done,
										   hal->chunk, length));
		}
		if (status != CL_OK) {
			(void)cl_hal_update_abort(hal);
			return status;
		}
		done += length;
	}
	return cl_hal_update_end(hal);
}

/* Persistent key changes join the transaction (HAL-19, BP-24); the key map rolls back with the data. */
cl_status cl_hal_txn_begin(cl_hal *hal)
{
	if (hal->in_transaction) {
		return CL_FATAL;
	}
	TRY(recover(hal));
	TRY(journal_status(hal->store, cl_journal_txn_begin(&hal->store->journal)));
	hal->in_transaction = true;
	return CL_OK;
}

cl_status cl_hal_txn_abort(cl_hal *hal)
{
	bool was_in_transaction = hal->in_transaction;
	hal->in_transaction = false;
	if (!was_in_transaction || hal->store->is_down) {
		return CL_OK;
	}
	TRY(journal_status(hal->store, cl_journal_txn_abort(&hal->store->journal)));
	return load_key_map(hal);
}

cl_status cl_hal_txn_commit(cl_hal *hal)
{
	if (!hal->in_transaction) {
		return CL_FATAL;
	}
	hal->in_transaction = false;
	cl_status status = journal_status(hal->store, cl_journal_txn_commit(&hal->store->journal));
	if (status == CL_COMMIT_FAILED) {
		/* Rolled back. */
		TRY(load_key_map(hal));
	}
	if (status != CL_OK) {
		return status;
	}
	/* The key map as it is now is committed. */
	memset(hal->committed_slots, 0, sizeof hal->committed_slots);
	for (uint32_t i = 0; i < CL_TFM_PERSISTENT_KEYS; i++) {
		if (hal->persistent_keys[i].used) {
			hal->committed_slots[hal->persistent_keys[i].backend_slot] = true;
			hal->persistent_keys[i].is_new = false;
		}
	}
	sweep(hal);
	return CL_OK;
}

/* Descriptors. */

/* A small input whole: its pointer, or read from persistent storage into the HAL's memory (HAL-11). */
static const uint8_t *input_bytes(cl_hal *hal, const cl_in *input, unsigned slot, cl_status *status)
{
	*status = CL_OK;
	if (input->ptr != NULL) {
		return input->ptr;
	}
	if (input->len > sizeof hal->inputs[slot]) {
		*status = CL_ERR_CAPACITY;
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

/* Where the bytes of an input go, a chunk at a time. */
typedef psa_status_t (*sink)(void *operation, const uint8_t *bytes, size_t length);

/* The bytes [from, from + length) of an input, a chunk at a time, to a sink. */
static cl_status feed(cl_hal *hal, const cl_in *input, uint32_t from, uint32_t length, sink to, void *operation)
{
	for (uint32_t done = 0; done < length;) {
		uint32_t chunk_length = minimum(length - done, CL_TFM_CHUNK);
		const uint8_t *bytes = hal->chunk;
		if (input->ptr != NULL) {
			bytes = input->ptr + from + done;
		} else {
			TRY(input->read(input, from + done, hal->chunk, chunk_length));
		}
		if (to(operation, bytes, chunk_length) != PSA_SUCCESS) {
			return CL_FATAL;
		}
		done += chunk_length;
	}
	return CL_OK;
}

static psa_status_t hash_sink(void *operation, const uint8_t *bytes, size_t length)
{
	return psa_hash_update((psa_hash_operation_t *)operation, bytes, length);
}

static psa_status_t mac_sink(void *operation, const uint8_t *bytes, size_t length)
{
	return psa_mac_update((psa_mac_operation_t *)operation, bytes, length);
}

static psa_status_t associated_data_sink(void *operation, const uint8_t *bytes, size_t length)
{
	return psa_aead_update_ad((psa_aead_operation_t *)operation, bytes, length);
}

/* Writes a computed result: capacity last (HAL-10). */
static cl_status write_result(const cl_out *output, const uint8_t *source, uint32_t length, uint32_t *written)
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
	cl_status status = feed(hal, input, 0, input->len, hash_sink, &operation);
	if (status == CL_OK &&
	    (psa_hash_finish(&operation, hash, SHA256_SIZE, &length) != PSA_SUCCESS || length != SHA256_SIZE)) {
		status = CL_FATAL;
	}
	(void)psa_hash_abort(&operation);
	return status;
}

/* The generator. */

#ifdef CL_TFM_TEST_HOOKS
/* The host HAL's: SHA-256(seed || counter), the counter big-endian on 8 bytes (HAL-31). */
static cl_status generate(cl_hal *hal, uint8_t *destination, uint32_t length)
{
	uint8_t block[CL_TFM_SEED + COUNTER_SIZE];
	uint8_t hash[SHA256_SIZE];
	memcpy(block, hal->seed, hal->seed_length);
	for (uint32_t done = 0; done < length;) {
		uint64_t counter = hal->counter;
		hal->counter++;
		size_t hash_length = 0;
		for (int i = 0; i < (int)COUNTER_SIZE; i++) {
			block[hal->seed_length + (uint32_t)i] =
				(uint8_t)(counter >> (CHAR_BIT * ((int)COUNTER_SIZE - 1 - i)));
		}
		if (psa_hash_compute(PSA_ALG_SHA_256, block, hal->seed_length + COUNTER_SIZE, hash, sizeof hash,
				     &hash_length) != PSA_SUCCESS) {
			return CL_FATAL;
		}
		uint32_t chunk_length = minimum(length - done, SHA256_SIZE);
		memcpy(destination + done, hash, chunk_length);
		done += chunk_length;
	}
	memset(hash, 0, sizeof hash);
	return CL_OK;
}

/* The order of P-256, less one. */
static const uint8_t P256_N_MINUS_1[P256_SCALAR_SIZE] = {
	0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x50};

/* A 288-bit number in 32-bit words, the lowest first: room for twice the modulus. */
#define WORDS          9u
#define MODULUS_WORDS  8u
#define SOURCE_BITS    (SCALAR_SOURCE_SIZE * CHAR_BIT)
#define TOP_BIT        31u
#define BORROW_BIT     63u
#define BYTES_PER_WORD 4u

/* The big-endian bytes of word i of a 32-byte number, in place i of a little-endian word. */
static uint32_t word_of(const uint8_t *number, int i)
{
	const uint8_t *word = number + P256_SCALAR_SIZE - BYTES_PER_WORD * (i + 1);
	const uint8_t bytes[BYTES_PER_WORD] = {word[FOURTH], word[THIRD], word[SECOND], word[0]};
	return get_le32(bytes);
}

/*
 * d = 1 + (x mod (n - 1)) for a 40-byte big-endian x, as the host HAL and the Python VM generate a P-256 scalar. The
 * remainder is computed a bit at a time: r = 2r + the next bit of x, then r -= m if r >= m.
 */
static void reduce_scalar(const uint8_t source[SCALAR_SOURCE_SIZE], uint8_t reduced[P256_SCALAR_SIZE])
{
	uint32_t remainder[WORDS] = {0};
	uint32_t modulus[WORDS] = {0};
	for (int i = 0; i < (int)MODULUS_WORDS; i++) {
		modulus[i] = word_of(P256_N_MINUS_1, i);
	}
	for (int bit = 0; bit < (int)SOURCE_BITS; bit++) {
		uint32_t carry = (source[bit / CHAR_BIT] >> (CHAR_BIT - 1 - bit % CHAR_BIT)) & 1u;
		for (int i = 0; i < (int)WORDS; i++) {
			uint32_t top = remainder[i] >> TOP_BIT;
			remainder[i] = (remainder[i] << 1) | carry;
			carry = top;
		}
		int at_least = 1;
		for (int i = (int)WORDS - 1; i >= 0; i--) {
			if (remainder[i] != modulus[i]) {
				at_least = remainder[i] > modulus[i];
				break;
			}
		}
		if (at_least) {
			uint32_t borrow = 0;
			for (int i = 0; i < (int)WORDS; i++) {
				uint64_t difference = (uint64_t)remainder[i] - modulus[i] - borrow;
				remainder[i] = (uint32_t)difference;
				borrow = (uint32_t)(difference >> BORROW_BIT);
			}
		}
	}
	/* + 1 */
	for (int i = 0, carry = 1; i < (int)WORDS && carry; i++) {
		remainder[i]++;
		carry = remainder[i] == 0;
	}
	for (int i = 0; i < (int)MODULUS_WORDS; i++) {
		uint8_t *word = reduced + P256_SCALAR_SIZE - BYTES_PER_WORD * (i + 1);
		word[FOURTH] = (uint8_t)remainder[i];
		word[THIRD] = (uint8_t)(remainder[i] >> (SECOND * CHAR_BIT));
		word[SECOND] = (uint8_t)(remainder[i] >> (THIRD * CHAR_BIT));
		word[0] = (uint8_t)(remainder[i] >> (FOURTH * CHAR_BIT));
	}
}
#endif

/* Keys (HAL-21 to HAL-24). */

static cl_tfm_key *find_key(cl_hal *hal, uint32_t id)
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

static cl_tfm_key *find_key_by_serial(cl_hal *hal, uint32_t serial)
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
		psa_set_key_algorithm(attributes, HMAC_SHA256);
		break;
	case CL_KEY_EC_P256_PRIVATE:
		psa_set_key_type(attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
		psa_set_key_bits(attributes, P256_KEY_BITS);
		psa_set_key_usage_flags(attributes, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_VERIFY_HASH |
							    PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE |
							    PSA_KEY_USAGE_DERIVE);
		psa_set_key_algorithm(attributes, ECDSA_SHA256);
		psa_set_key_enrollment_algorithm(attributes, PSA_ALG_ECDH);
		break;
	default:
		psa_set_key_type(attributes, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
		psa_set_key_bits(attributes, P256_KEY_BITS);
		psa_set_key_usage_flags(attributes, PSA_KEY_USAGE_VERIFY_HASH | PSA_KEY_USAGE_VERIFY_MESSAGE);
		psa_set_key_algorithm(attributes, ECDSA_SHA256);
		break;
	}
}

/*
 * A new key, from material (when it isn't NULL) or generated by the backend. A persistent key gets a free backend slot
 * that the committed map doesn't name, and its map entry.
 */
static cl_status add_key(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const uint8_t *material,
			 uint32_t length)
{
	bool persistent = storage == CL_STORAGE_PERSISTENT;
	cl_tfm_key *table = persistent ? hal->persistent_keys : hal->volatile_keys;
	cl_tfm_key *key = NULL;
	unsigned capacity = persistent ? CL_TFM_PERSISTENT_KEYS : CL_TFM_VOLATILE_KEYS;
	uint32_t slot = 0;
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
	psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
	set_policy(&attributes, (uint8_t)type, length);
	if (persistent) {
		bool taken[CL_TFM_SLOTS];
		memcpy(taken, hal->committed_slots, sizeof taken);
		for (unsigned i = 0; i < CL_TFM_PERSISTENT_KEYS; i++) {
			if (hal->persistent_keys[i].used) {
				taken[hal->persistent_keys[i].backend_slot] = true;
			}
		}
		while (slot < CL_TFM_SLOTS && taken[slot]) {
			slot++;
		}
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
	if (!persistent) {
		return CL_OK;
	}
	key->backend_slot = (uint8_t)slot;
	key->is_new = hal->in_transaction;
	cl_status status = save_entry(hal, (uint32_t)(key - hal->persistent_keys));
	if (status != CL_OK) {
		(void)psa_destroy_key(backend);
		memset(key, 0, sizeof *key);
		return status;
	}
	if (!hal->in_transaction) {
		hal->committed_slots[slot] = true;
	}
	return CL_OK;
}

cl_status cl_hal_key_info(cl_hal *hal, uint32_t id, cl_key_type *type, cl_key_storage *storage)
{
	TRY(recover(hal));
	const cl_tfm_key *key = find_key(hal, id);
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	*type = (cl_key_type)key->type;
	*storage = (cl_key_storage)key->storage;
	return CL_OK;
}

cl_status cl_hal_key_generate(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage)
{
	TRY(recover(hal));
	uint32_t length = type == CL_KEY_AES128 ? AES128_KEY_SIZE : KEY_SIZE;
#ifdef CL_TFM_TEST_HOOKS
	/* The host HAL's generation, from the deterministic generator, before the capacity check. */
	uint8_t material[SCALAR_SOURCE_SIZE];
	cl_status status;
	if (type == CL_KEY_EC_P256_PRIVATE) {
		TRY(generate(hal, material, SCALAR_SOURCE_SIZE));
		uint8_t reduced[P256_SCALAR_SIZE];
		reduce_scalar(material, reduced);
		memcpy(material, reduced, P256_SCALAR_SIZE);
		memset(reduced, 0, sizeof reduced);
	} else {
		TRY(generate(hal, material, length));
	}
	status = add_key(hal, id, type, storage, material, length);
	memset(material, 0, sizeof material);
	return status;
#else
	return add_key(hal, id, type, storage, NULL, length);
#endif
}

cl_status cl_hal_key_import(cl_hal *hal, uint32_t id, cl_key_type type, cl_key_storage storage, const cl_in *material)
{
	TRY(recover(hal));
	IN(bytes, material, 0);
	return add_key(hal, id, type, storage, bytes, material->len);
}

cl_status cl_hal_key_export_public(cl_hal *hal, uint32_t id, const cl_out *out, uint32_t *written)
{
	const cl_tfm_key *key = find_key(hal, id);
	size_t length = 0;
	if (key == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (psa_export_public_key(key->backend_id, hal->result, P256_POINT_SIZE, &length) != PSA_SUCCESS ||
	    length != P256_POINT_SIZE) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, P256_POINT_SIZE, written);
}

/*
 * A persistent key the committed map names is destroyed once its deletion commits: by the sweep after the commit,
 * or here, when the deletion commits on its own. One the open transaction created goes at once (JNL-26).
 */
cl_status cl_hal_key_delete(cl_hal *hal, uint32_t id)
{
	TRY(recover(hal));
	cl_tfm_key *key = find_key(hal, id);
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
	TRY(recover(hal));
	for (unsigned i = 0; i < CL_TFM_VOLATILE_KEYS; i++) {
		cl_tfm_key *key = &hal->volatile_keys[i];
		if (key->used && (storage == CL_STORAGE_VOLATILE || key->storage == storage)) {
			(void)psa_destroy_key(key->backend_id);
			memset(key, 0, sizeof *key);
		}
	}
	return CL_OK;
}

/* One-shot cryptography (HAL-25). */

cl_status cl_hal_digest(cl_hal *hal, cl_digest_alg alg, const cl_in *data, const cl_out *out, uint32_t *written)
{
	(void)alg;
	TRY(hash_of(hal, data, hal->result));
	return write_result(out, hal->result, SHA256_SIZE, written);
}

cl_status cl_hal_mac(cl_hal *hal, uint32_t key, cl_mac_alg alg, const cl_in *data, const cl_out *out, uint32_t *written)
{
	(void)alg;
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	psa_mac_operation_t operation = PSA_MAC_OPERATION_INIT;
	size_t length = 0;
	if (psa_mac_sign_setup(&operation, found->backend_id, HMAC_SHA256) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	cl_status status = feed(hal, data, 0, data->len, mac_sink, &operation);
	if (status == CL_OK && (psa_mac_sign_finish(&operation, hal->result, SHA256_SIZE, &length) != PSA_SUCCESS ||
				length != SHA256_SIZE)) {
		status = CL_FATAL;
	}
	(void)psa_mac_abort(&operation);
	return status != CL_OK ? status : write_result(out, hal->result, SHA256_SIZE, written);
}

static cl_status sign_hash(cl_hal *hal, const cl_tfm_key *key, const uint8_t *hash, uint32_t length, const cl_out *out,
			   uint32_t *written)
{
	size_t signature_length = 0;
	if (psa_sign_hash(key->backend_id, ECDSA_SHA256, hash, length, hal->result, ECDSA_SIGNATURE_SIZE,
			  &signature_length) != PSA_SUCCESS ||
	    signature_length != ECDSA_SIGNATURE_SIZE) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, ECDSA_SIGNATURE_SIZE, written);
}

/* An invalid signature, of any length, verifies as false: never an error (BP-29). */
static cl_status verify_hash(cl_hal *hal, const cl_tfm_key *key, const uint8_t *hash, uint32_t length,
			     const cl_in *signature, bool *valid)
{
	*valid = false;
	IN(signature_bytes, signature, 1);
	if (signature->len != ECDSA_SIGNATURE_SIZE) {
		return CL_OK;
	}
	psa_status_t status =
		psa_verify_hash(key->backend_id, ECDSA_SHA256, hash, length, signature_bytes, ECDSA_SIGNATURE_SIZE);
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
	uint8_t hash[SHA256_SIZE];
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	TRY(hash_of(hal, message, hash));
	return sign_hash(hal, found, hash, SHA256_SIZE, out, written);
}

cl_status cl_hal_sign_digest(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *digest, const cl_out *out,
			     uint32_t *written)
{
	(void)alg;
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(bytes, digest, 0);
	return sign_hash(hal, found, bytes, digest->len, out, written);
}

cl_status cl_hal_verify(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *message, const cl_in *signature,
			bool *valid)
{
	(void)alg;
	uint8_t hash[SHA256_SIZE];
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	TRY(hash_of(hal, message, hash));
	return verify_hash(hal, found, hash, SHA256_SIZE, signature, valid);
}

cl_status cl_hal_verify_digest(cl_hal *hal, uint32_t key, cl_sig_alg alg, const cl_in *digest, const cl_in *signature,
			       bool *valid)
{
	(void)alg;
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(bytes, digest, 0);
	return verify_hash(hal, found, bytes, digest->len, signature, valid);
}

cl_status cl_hal_agree(cl_hal *hal, uint32_t key, const cl_in *peer, const cl_out *out, uint32_t *written)
{
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(point, peer, 0);
	if (peer->len != P256_POINT_SIZE || point[0] != UNCOMPRESSED_POINT) {
		return CL_ERR_MALFORMED;
	}
	size_t length = 0;
	psa_status_t status = psa_raw_key_agreement(PSA_ALG_ECDH, found->backend_id, point, P256_POINT_SIZE,
						    hal->result, ECDH_SECRET_SIZE, &length);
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
	if (length > out->cap || length > CL_TFM_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
	psa_key_derivation_operation_t operation = PSA_KEY_DERIVATION_OPERATION_INIT;
	psa_status_t status = psa_key_derivation_setup(&operation, PSA_ALG_HKDF(PSA_ALG_SHA_256));
	if (status == PSA_SUCCESS) {
		status = psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_SALT, salt_bytes,
							salt->len);
	}
	if (status == PSA_SUCCESS) {
		status = psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_SECRET, secret_bytes,
							secret->len);
	}
	if (status == PSA_SUCCESS) {
		status = psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_INFO, info_bytes,
							info->len);
	}
	for (uint32_t done = 0; status == PSA_SUCCESS && done < length; done += CL_TFM_CHUNK) {
		status = psa_key_derivation_output_bytes(&operation, hal->result + done,
							 minimum(length - done, CL_TFM_CHUNK));
	}
	(void)psa_key_derivation_abort(&operation);
	return status != PSA_SUCCESS ? CL_FATAL : write_result(out, hal->result, length, written);
}

cl_status cl_hal_cipher(cl_hal *hal, uint32_t key, cl_cipher_alg alg, cl_direction direction, const cl_in *iv,
			const cl_in *input, const cl_out *out, uint32_t *written)
{
	(void)alg;
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	IN(iv_bytes, iv, 0);
	if (iv->len != AES_BLOCK_SIZE || input->len % AES_BLOCK_SIZE != 0) {
		return CL_ERR_MALFORMED;
	}
	if (input->len > CL_TFM_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
	psa_cipher_operation_t operation = PSA_CIPHER_OPERATION_INIT;
	size_t length = 0;
	size_t total = 0;
	psa_status_t status = direction == CL_ENCRYPT
				      ? psa_cipher_encrypt_setup(&operation, found->backend_id, PSA_ALG_CBC_NO_PADDING)
				      : psa_cipher_decrypt_setup(&operation, found->backend_id, PSA_ALG_CBC_NO_PADDING);
	if (status == PSA_SUCCESS) {
		status = psa_cipher_set_iv(&operation, iv_bytes, AES_BLOCK_SIZE);
	}
	for (uint32_t done = 0; status == PSA_SUCCESS && done < input->len;) {
		uint32_t chunk_length = minimum(input->len - done, CL_TFM_CHUNK);
		const uint8_t *bytes = hal->chunk;
		if (input->ptr != NULL) {
			bytes = input->ptr + done;
		} else if (input->read(input, done, hal->chunk, chunk_length) != CL_OK) {
			status = PSA_ERROR_GENERIC_ERROR;
		}
		if (status == PSA_SUCCESS) {
			status = psa_cipher_update(&operation, bytes, chunk_length, hal->result + total,
						   CL_TFM_SCRATCH - total, &length);
		}
		total += length;
		done += chunk_length;
	}
	if (status == PSA_SUCCESS) {
		status = psa_cipher_finish(&operation, hal->result + total, CL_TFM_SCRATCH - total, &length);
		total += length;
	}
	(void)psa_cipher_abort(&operation);
	if (status != PSA_SUCCESS || total != input->len) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, input->len, written);
}

cl_status cl_hal_aead(cl_hal *hal, uint32_t key, cl_aead_alg alg, cl_direction direction, const cl_in *nonce,
		      const cl_in *aad, const cl_in *input, const cl_out *out, uint32_t *written)
{
	(void)alg;
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	if (nonce->len != GCM_NONCE_SIZE || (direction == CL_DECRYPT && input->len < GCM_TAG_SIZE)) {
		return CL_ERR_MALFORMED;
	}
	uint32_t result_length = direction == CL_ENCRYPT ? input->len + GCM_TAG_SIZE : input->len - GCM_TAG_SIZE;
	uint32_t body = direction == CL_ENCRYPT ? input->len : result_length;
	if (result_length > out->cap || result_length > CL_TFM_SCRATCH) {
		/* Before the tag is checked (BP-8). */
		return CL_ERR_CAPACITY;
	}
	IN(nonce_bytes, nonce, 0);
	uint8_t tag[GCM_TAG_SIZE];
	if (direction == CL_DECRYPT) {
		/* The tag follows the ciphertext. */
		if (input->ptr != NULL) {
			memcpy(tag, input->ptr + body, GCM_TAG_SIZE);
		} else {
			TRY(input->read(input, body, tag, GCM_TAG_SIZE));
		}
	}
	psa_aead_operation_t operation = PSA_AEAD_OPERATION_INIT;
	size_t length = 0;
	size_t total = 0;
	psa_status_t status = direction == CL_ENCRYPT
				      ? psa_aead_encrypt_setup(&operation, found->backend_id, PSA_ALG_GCM)
				      : psa_aead_decrypt_setup(&operation, found->backend_id, PSA_ALG_GCM);
	if (status == PSA_SUCCESS) {
		status = psa_aead_set_nonce(&operation, nonce_bytes, GCM_NONCE_SIZE);
	}
	if (status == PSA_SUCCESS && feed(hal, aad, 0, aad->len, associated_data_sink, &operation) != CL_OK) {
		status = PSA_ERROR_GENERIC_ERROR;
	}
	for (uint32_t done = 0; status == PSA_SUCCESS && done < body;) {
		uint32_t chunk_length = minimum(body - done, CL_TFM_CHUNK);
		const uint8_t *bytes = hal->chunk;
		if (input->ptr != NULL) {
			bytes = input->ptr + done;
		} else if (input->read(input, done, hal->chunk, chunk_length) != CL_OK) {
			status = PSA_ERROR_GENERIC_ERROR;
		}
		if (status == PSA_SUCCESS) {
			status = psa_aead_update(&operation, bytes, chunk_length, hal->result + total,
						 CL_TFM_SCRATCH - total, &length);
		}
		total += length;
		done += chunk_length;
	}
	if (status == PSA_SUCCESS && direction == CL_ENCRYPT) {
		size_t tag_length = 0;
		status = psa_aead_finish(&operation, hal->result + total, CL_TFM_SCRATCH - total, &length,
					 hal->result + body, GCM_TAG_SIZE, &tag_length);
		total += length;
		if (status == PSA_SUCCESS && tag_length != GCM_TAG_SIZE) {
			status = PSA_ERROR_GENERIC_ERROR;
		}
		total += tag_length;
	} else if (status == PSA_SUCCESS) {
		status = psa_aead_verify(&operation, hal->result + total, CL_TFM_SCRATCH - total, &length, tag,
					 GCM_TAG_SIZE);
		total += length;
	}
	(void)psa_aead_abort(&operation);
	if (status == PSA_ERROR_INVALID_SIGNATURE) {
		/* Nothing is written (HAL-8). */
		return CL_ERR_AUTH_FAILED;
	}
	if (status != PSA_SUCCESS || total != result_length) {
		return CL_FATAL;
	}
	return write_result(out, hal->result, result_length, written);
}

/* Multi-part cryptography (HAL-26, HAL-27). */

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
	const cl_tfm_key *key = find_key_by_serial(hal, operation->serial);
	*gone = key == NULL;
	return key;
}

cl_status cl_hal_op_begin(cl_hal *hal, void *ctx, cl_op_purpose purpose, uint32_t key, unsigned alg)
{
	(void)alg;
	tfm_operation *operation = (tfm_operation *)ctx;
	/* All zeros is a valid initial PSA operation. */
	memset(operation, 0, sizeof *operation);
	operation->purpose = (uint8_t)purpose;
	if (purpose == CL_OP_DIGEST) {
		return psa_hash_setup(&operation->state.hash, PSA_ALG_SHA_256) == PSA_SUCCESS ? CL_OK : CL_FATAL;
	}
	const cl_tfm_key *found = find_key(hal, key);
	if (found == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	operation->serial = found->serial;
	if (purpose != CL_OP_MAC) {
		return psa_hash_setup(&operation->state.hash, PSA_ALG_SHA_256) == PSA_SUCCESS ? CL_OK : CL_FATAL;
	}
	return psa_mac_sign_setup(&operation->state.mac, found->backend_id, HMAC_SHA256) == PSA_SUCCESS ? CL_OK
													: CL_FATAL;
}

cl_status cl_hal_op_update(cl_hal *hal, void *ctx, const cl_in *data)
{
	tfm_operation *operation = (tfm_operation *)ctx;
	bool gone;
	(void)operation_key(hal, operation, &gone);
	if (gone) {
		return CL_ERR_INVALID_STATE;
	}
	return operation->purpose == CL_OP_MAC ? feed(hal, data, 0, data->len, mac_sink, &operation->state.mac)
					       : feed(hal, data, 0, data->len, hash_sink, &operation->state.hash);
}

cl_status cl_hal_op_abort(cl_hal *hal, void *ctx)
{
	(void)hal;
	tfm_operation *operation = (tfm_operation *)ctx;
	if (operation->purpose == CL_OP_MAC) {
		(void)psa_mac_abort(&operation->state.mac);
	} else {
		(void)psa_hash_abort(&operation->state.hash);
	}
	memset(operation, 0, sizeof *operation);
	return CL_OK;
}

cl_status cl_hal_op_finish(cl_hal *hal, void *ctx, const cl_out *out, uint32_t *written)
{
	tfm_operation *operation = (tfm_operation *)ctx;
	bool gone;
	const cl_tfm_key *key = operation_key(hal, operation, &gone);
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
		status = psa_hash_finish(&operation->state.hash, hash, SHA256_SIZE, &length);
		if (status == PSA_SUCCESS) {
			status = psa_sign_hash(key->backend_id, ECDSA_SHA256, hash, SHA256_SIZE, hal->result,
					       ECDSA_SIGNATURE_SIZE, &length);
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
	tfm_operation *operation = (tfm_operation *)ctx;
	bool gone;
	const cl_tfm_key *key = operation_key(hal, operation, &gone);
	*valid = false;
	if (gone || operation->purpose != CL_OP_VERIFY) {
		return CL_ERR_INVALID_STATE;
	}
	uint8_t hash[SHA256_SIZE];
	size_t length = 0;
	psa_status_t status = psa_hash_finish(&operation->state.hash, hash, SHA256_SIZE, &length);
	(void)cl_hal_op_abort(hal, ctx);
	if (status != PSA_SUCCESS) {
		return CL_FATAL;
	}
	return verify_hash(hal, key, hash, SHA256_SIZE, signature, valid);
}

/* Randomness (HAL-28). */

cl_status cl_hal_random(cl_hal *hal, const cl_out *out)
{
	if (out->cap > CL_TFM_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
#ifdef CL_TFM_TEST_HOOKS
	TRY(generate(hal, hal->result, out->cap));
#else
	if (psa_generate_random(hal->result, out->cap) != PSA_SUCCESS) {
		return CL_FATAL;
	}
#endif
	return write_result(out, hal->result, out->cap, NULL);
}

/* Test hooks (HAL-31). */
#ifdef CL_TFM_TEST_HOOKS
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
	hal->store->cut_at_commit = n;
	return CL_OK;
}

/* The index of the resource id, or CL_TFM_RESOURCES. */
static unsigned find_resource(cl_hal *hal, uint32_t id)
{
	for (unsigned i = 0; i < CL_TFM_RESOURCES; i++) {
		if (hal->resources[i].used && hal->resources[i].id == id) {
			return i;
		}
	}
	return CL_TFM_RESOURCES;
}

cl_status cl_hal_test_resource_create(cl_hal *hal, uint32_t id, uint32_t kind)
{
	if (find_resource(hal, id) < CL_TFM_RESOURCES) {
		return CL_ERR_ALREADY_EXISTS;
	}
	for (unsigned i = 0; i < CL_TFM_RESOURCES; i++) {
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
	if (i == CL_TFM_RESOURCES) {
		return CL_ERR_NOT_FOUND;
	}
	*kind = hal->resources[i].kind;
	*value = hal->resources[i].value;
	return CL_OK;
}

cl_status cl_hal_test_resource_set(cl_hal *hal, uint32_t id, uint32_t value)
{
	unsigned i = find_resource(hal, id);
	if (i == CL_TFM_RESOURCES) {
		return CL_ERR_NOT_FOUND;
	}
	hal->resources[i].value = value;
	return CL_OK;
}

cl_status cl_hal_test_resource_delete(cl_hal *hal, uint32_t id)
{
	unsigned i = find_resource(hal, id);
	if (i == CL_TFM_RESOURCES) {
		return CL_ERR_NOT_FOUND;
	}
	memset(&hal->resources[i], 0, sizeof hal->resources[i]);
	return CL_OK;
}
#endif
