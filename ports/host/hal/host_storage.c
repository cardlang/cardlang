/*
 * host_storage.c - the host HAL's storage (HAL-15 to HAL-20): the partition, with atomic updates and transactions.
 *
 * Storage is in RAM, where recovery is immediate: a power loss injected at a commit (the interrupt hook) undoes it,
 * then the call returns CL_FATAL, which the VM reports as "no result" (VEX-43, HAL-6). A commit is a transaction's end,
 * or an atomic update or a persistent key change made outside a transaction.
 *
 * Or, after cl_host_use_journal, storage is in the journal (ports/journal/README.md) on a simulated flash, with the
 * persistent keys in its key map, where the test hook's power cut is a real one, and recovery runs at the next call.
 */
#include <limits.h>
#include <string.h>

#include "host_internal.h"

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

bool cl_host_cuts_power(cl_hal *hal)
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
	if (commits && cl_host_cuts_power(hal)) {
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
	hal->flash.kind = CL_ERASE_MEMORY;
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

cl_status cl_host_save_persistent_key(cl_hal *hal, unsigned index)
{
	uint8_t entry[CL_HOST_KEY_MAP_ENTRY];
	uint32_t offset = index * CL_HOST_KEY_MAP_ENTRY;
	key_to_entry(&hal->persistent_keys[index], entry);
	cl_status status = journal_status(
		hal, cl_journal_update_begin(&hal->journal, KEY_MAP_PARTITION, offset, CL_HOST_KEY_MAP_ENTRY));
	if (status == CL_OK) {
		status = journal_status(hal,
					cl_journal_update_write(&hal->journal, offset, entry, CL_HOST_KEY_MAP_ENTRY));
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

cl_status cl_host_recover(cl_hal *hal)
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
	TRY(cl_host_recover(hal));
	if (offset > hal->partition_size || length > hal->partition_size - offset) {
		return CL_FATAL;
	}
	return journal_status(hal, cl_journal_read(&hal->journal, DATA_PARTITION, offset, destination, length));
}

static cl_status journal_update_begin(cl_hal *hal, uint32_t offset, uint32_t length)
{
	TRY(cl_host_recover(hal));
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

/* cl_hal_copy in the journal: the whole source first (HAL-18). */
static cl_status journal_copy(cl_hal *hal, uint32_t destination_offset, uint32_t source_offset, uint32_t length)
{
	if (length > CL_HOST_ATOMIC) {
		return CL_TXN_CAPACITY;
	}
	TRY(journal_read(hal, source_offset, hal->result, length));
	TRY(journal_update_begin(hal, destination_offset, length));
	cl_status status =
		journal_status(hal, cl_journal_update_write(&hal->journal, destination_offset, hal->result, length));
	if (status != CL_OK) {
		(void)cl_hal_update_abort(hal);
		return status;
	}
	return journal_update_end(hal);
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

cl_status cl_hal_read(cl_hal *hal, uint32_t offset, uint8_t *destination, uint32_t length)
{
	if (hal->uses_journal) {
		return journal_read(hal, offset, destination, length);
	}
	if (offset > CL_HOST_PARTITION || length > CL_HOST_PARTITION - offset) {
		return CL_FATAL;
	}
	/* An open update is invisible (HAL-20). */
	memcpy(destination, current_partition(hal) + offset, length);
	return CL_OK;
}

cl_status cl_hal_update_begin(cl_hal *hal, uint32_t offset, uint32_t length)
{
	if (hal->uses_journal) {
		return journal_update_begin(hal, offset, length);
	}
	if (hal->update.is_open || offset > CL_HOST_PARTITION || length > CL_HOST_PARTITION - offset) {
		return CL_FATAL;
	}
	if (length > CL_HOST_ATOMIC) {
		return CL_TXN_CAPACITY;
	}
	if (hal->in_transaction && hal->pending_bytes + length > CL_HOST_TXN) {
		return CL_TXN_CAPACITY;
	}
	hal->update.is_open = true;
	hal->update.offset = offset;
	hal->update.length = length;
	memcpy(hal->update.data, current_partition(hal) + offset, length);
	return CL_OK;
}

cl_status cl_hal_update_write(cl_hal *hal, uint32_t offset, const uint8_t *source, uint32_t length)
{
	if (!hal->update.is_open || offset < hal->update.offset ||
	    length > hal->update.length - (offset - hal->update.offset)) {
		return CL_FATAL;
	}
	if (hal->uses_journal) {
		return journal_status(hal, cl_journal_update_write(&hal->journal, offset, source, length));
	}
	memcpy(hal->update.data + (offset - hal->update.offset), source, length);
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
	if (!hal->in_transaction && cl_host_cuts_power(hal)) {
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

cl_status cl_hal_copy(cl_hal *hal, uint32_t destination_offset, uint32_t source_offset, uint32_t length)
{
	if (hal->uses_journal) {
		return journal_copy(hal, destination_offset, source_offset, length);
	}
	if (source_offset > CL_HOST_PARTITION || length > CL_HOST_PARTITION - source_offset) {
		return CL_FATAL;
	}
	TRY(cl_hal_update_begin(hal, destination_offset, length));
	/* The whole source first (HAL-18). */
	memmove(hal->update.data, current_partition(hal) + source_offset, length);
	return cl_hal_update_end(hal);
}

/* Persistent key changes join the transaction (HAL-19, BP-24). */
cl_status cl_hal_txn_begin(cl_hal *hal)
{
	if (hal->in_transaction) {
		return CL_FATAL;
	}
	if (hal->uses_journal) {
		TRY(cl_host_recover(hal));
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
	if (cl_host_cuts_power(hal)) {
		/* The test hook: power loss during the commit, and recovery undoes the transaction. */
		(void)cl_hal_txn_abort(hal);
		return CL_FATAL;
	}
	memcpy(hal->partition, hal->shadow, CL_HOST_PARTITION);
	hal->in_transaction = false;
	return CL_OK;
}
