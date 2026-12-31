/*
 * tfm_store.c - the TF-M HAL's store (hal_tfm.h): the journal on the flash region of the CARDLANG_FLASH partition,
 * shared by every application, recovery after a power cut, a new partition, and the install record.
 */
#include <string.h>

#include "cardlang_tfm.h"
#include "psa/client.h"
#include "psa_manifest/sid.h"
#include "tfm_internal.h"
#ifdef CL_TFM_DEMO
#include "psa/service.h"
#endif

/* The journal's records that commit (JNL-9): a commit record, or a segment with its commit bit. */
#define COMMIT_RECORD     0xC0u
#define SEGMENT_RECORD    0x5Eu
#define SEGMENT_COMMITS   0x01u
#define RECORD_HEAD_BYTES 2u

/*
 * The journal's program unit: 8 bytes, as the host HAL's, or the flash's own unit when that is a larger multiple of 8.
 * The flash's erased value, and the journal's geometry on it, as the host HAL's (JNL-29).
 */
#define MIN_PROGRAM_UNIT 8u
#define FLASH_ERASED     0xFFu
#define LOG_SECTORS      8u
#define SPARE_SECTORS    1u
#define STAGING_SIZE     256u
#define INDEX_ENTRIES    128u
#define ALLOWANCE        64u
/* What a sector holds of a page: all but its header and its two confirmations, each in whole program units. */
#define PAGE_HEADER      32u
#define CONFIRMATION     4u
#define CONFIRMATIONS    2u

/* The requests to CARDLANG_FLASH: an address and a length, an address, or a sector. */
#define FLASH_READ_REQUEST    8u
#define FLASH_ADDRESS_REQUEST 4u
/* How much of the erased value a test writes at a time over a sector of overwrite memory. */
#define BLANK_PIECE           128u
/* The vectors of a request: one in; or, for a program, the address and the bytes. */
enum {
	ONE_VECTOR = 1,
	PROGRAM_VECTORS = 2
};
/* Its answer to CARDLANG_FLASH_INFO: the sector size, the region's sectors, the program unit, and the memory's kind. */
enum {
	INFO_SECTOR_SIZE = 0,
	INFO_REGION_SECTORS = 4,
	INFO_PROGRAM_UNIT = 8,
	INFO_MEMORY_KIND = 12,
	INFO_SIZE = 16
};

/* The install record: its state, then the identity. */
enum {
	RECORD_STATE = 0,
	RECORD_IDENTITY = 8
};
#define INSTALLED 1u

static int flash_read(void *context, uint32_t address, uint8_t *destination, uint32_t length)
{
	uint8_t request[FLASH_READ_REQUEST];
	(void)context;
	cl_tfm_put_le32(request, address);
	cl_tfm_put_le32(request + FLASH_ADDRESS_REQUEST, length);
	psa_invec request_vector[ONE_VECTOR] = {{request, sizeof request}};
	psa_outvec answer[ONE_VECTOR] = {{destination, length}};
	psa_status_t status = psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_READ, request_vector, ONE_VECTOR,
				       answer, ONE_VECTOR);
	return status == PSA_SUCCESS ? 0 : 1;
}

static int send_program(uint32_t address, const uint8_t *source, uint32_t length)
{
	uint8_t request[FLASH_ADDRESS_REQUEST];
	cl_tfm_put_le32(request, address);
	psa_invec request_vectors[PROGRAM_VECTORS] = {{request, sizeof request}, {source, length}};
	psa_status_t status = psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_PROGRAM, request_vectors,
				       PROGRAM_VECTORS, NULL, 0);
	return status == PSA_SUCCESS ? 0 : 1;
}

#ifdef CL_TFM_DEMO
/* A cut lets a program's first half through: its length divided by this. */
#define CUT_DIVISOR 2u

/* What a power cut in the middle of a program can leave: the first half of the bytes, and behind them what was there
 * before. The device then restarts, whatever these calls of the flash return, since nothing goes on after a cut. */
static _Noreturn void cut_program(cl_tfm_store *store, uint32_t address, const uint8_t *source, uint32_t length)
{
	static uint8_t unit[CL_JOURNAL_MAX_UNIT];
	uint32_t unit_size = store->flash.program_unit;
	uint32_t half = length / CUT_DIVISOR;
	uint32_t whole_units = half / unit_size * unit_size;

	if (whole_units > 0) {
		(void)send_program(address, source, whole_units);
	}
	if (half > whole_units && flash_read(store, address + whole_units, unit, unit_size) == 0) {
		memcpy(unit, source + whole_units, half - whole_units);
		(void)send_program(address + whole_units, unit, unit_size);
	}
	psa_panic();
}
#endif

/*
 * A commit program is a commit record or a self-committing segment (JNL-9). The test hook cuts the power there, before
 * any of it reaches the flash, as the host HAL does. A demo build cuts it halfway, and restarts the device.
 */
static int flash_program(void *context, uint32_t address, const uint8_t *source, uint32_t length)
{
	cl_tfm_store *store = (cl_tfm_store *)context;
	bool commits =
		length >= RECORD_HEAD_BYTES &&
		(source[0] == COMMIT_RECORD || (source[0] == SEGMENT_RECORD && (source[1] & SEGMENT_COMMITS) != 0));
	if (commits && store->cut_at_commit != 0) {
		store->cut_at_commit--;
		if (store->cut_at_commit == 0) {
#ifdef CL_TFM_DEMO
			cut_program(store, address, source, length);
#endif
			store->is_down = true;
			return 1;
		}
	}
	return send_program(address, source, length);
}

static int flash_erase(void *context, uint32_t sector)
{
	uint8_t request[FLASH_ADDRESS_REQUEST];
	(void)context;
	cl_tfm_put_le32(request, sector);
	psa_invec request_vector[ONE_VECTOR] = {{request, sizeof request}};
	psa_status_t status =
		psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_ERASE, request_vector, ONE_VECTOR, NULL, 0);
	return status == PSA_SUCCESS ? 0 : 1;
}

static cl_status region_info(cl_tfm_store *store, uint32_t *sector_size, uint32_t *program_unit, uint32_t *kind)
{
	uint8_t info[INFO_SIZE];
	psa_outvec answer[ONE_VECTOR] = {{info, sizeof info}};
	if (psa_call(CARDLANG_FLASH_SERVICE_HANDLE, CARDLANG_FLASH_INFO, NULL, 0, answer, ONE_VECTOR) != PSA_SUCCESS) {
		return CL_FATAL;
	}
	*sector_size = cl_tfm_get_le32(info + INFO_SECTOR_SIZE);
	store->region_sectors = cl_tfm_get_le32(info + INFO_REGION_SECTORS);
	*program_unit = cl_tfm_get_le32(info + INFO_PROGRAM_UNIT);
	*kind = cl_tfm_get_le32(info + INFO_MEMORY_KIND);
	return CL_OK;
}

cl_status cl_tfm_journal_status(cl_tfm_store *store, cl_journal_status status)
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

/* Overwrite memory has no erase: the erased value is written over the sector instead, a piece at a time. */
static cl_status blank_sector(cl_tfm_store *store, uint32_t sector, uint32_t sector_size)
{
	uint8_t blank[BLANK_PIECE];
	memset(blank, FLASH_ERASED, sizeof blank);
	for (uint32_t offset = 0; offset < sector_size; offset += BLANK_PIECE) {
		if (flash_program(store, sector * sector_size + offset, blank, BLANK_PIECE) != 0) {
			return CL_FATAL;
		}
	}
	return CL_OK;
}

cl_status cl_tfm_store_erase(cl_tfm_store *store)
{
	uint32_t sector_size;
	uint32_t program_unit;
	uint32_t kind;
	TRY(region_info(store, &sector_size, &program_unit, &kind));
	if (kind == CL_OVERWRITE_MEMORY && sector_size % BLANK_PIECE != 0) {
		return CL_FATAL;
	}
	for (uint32_t sector = 0; sector < store->region_sectors; sector++) {
		if (kind == CL_OVERWRITE_MEMORY) {
			TRY(blank_sector(store, sector, sector_size));
		} else if (flash_erase(store, sector) != 0) {
			return CL_FATAL;
		}
	}
	return CL_OK;
}

/* The journal's partitions: one for each application's data, and one for its key map and install record. */
static uint32_t lay_out_partitions(cl_tfm_store *store, const uint32_t *sizes, uint32_t application_count)
{
	uint32_t total = 0;
	store->layout.partition_count = CL_TFM_PARTITIONS_PER_APPLICATION * application_count;
	for (uint32_t application = 0; application < application_count; application++) {
		uint32_t data = CL_TFM_PARTITIONS_PER_APPLICATION * application;
		store->layout.partition_sizes[data] = sizes[application] != 0 ? sizes[application] : 1u;
		store->layout.partition_sizes[data + 1u] = CL_TFM_META_SIZE;
		total += store->layout.partition_sizes[data] + CL_TFM_META_SIZE;
	}
	return total;
}

/* value, rounded up to a multiple of unit. */
static uint32_t round_up(uint32_t value, uint32_t unit)
{
	return (value + unit - 1u) / unit * unit;
}

/*
 * The journal's program unit on a flash whose own unit is flash_unit: 8 bytes if flash_unit is 1, 2, 4 or 8 bytes, so
 * that the journal writes whole flash units; flash_unit itself if it's larger and a multiple of 8, up to the journal's
 * limit, as the MCX N947's 128 bytes. 0 if neither.
 */
static uint32_t journal_unit(uint32_t flash_unit)
{
	if (flash_unit == 0) {
		return 0;
	}
	if (MIN_PROGRAM_UNIT % flash_unit == 0) {
		return MIN_PROGRAM_UNIT;
	}
	if (flash_unit % MIN_PROGRAM_UNIT == 0 && flash_unit <= CL_JOURNAL_MAX_UNIT) {
		return flash_unit;
	}
	return 0;
}

/*
 * The journal's geometry: 8-byte program units, or the flash's if larger, 8 log sectors and one spare, a 256-byte
 * staging buffer, as the host HAL's (JNL-29). The journal takes the first sectors of the region it needs.
 */
cl_status cl_tfm_store_open(cl_tfm_store *store, const uint32_t *sizes, uint32_t application_count)
{
	uint32_t sector_size;
	uint32_t program_unit;
	uint32_t kind;
	memset(store, 0, sizeof *store);
	if (application_count == 0 || application_count > CL_TFM_APPS ||
	    CL_TFM_PARTITIONS_PER_APPLICATION * application_count > CL_JOURNAL_MAX_PARTS) {
		return CL_FATAL;
	}
	TRY(region_info(store, &sector_size, &program_unit, &kind));
	uint32_t unit = journal_unit(program_unit);
	if (kind != CL_ERASE_MEMORY && kind != CL_OVERWRITE_MEMORY) {
		return CL_FATAL;
	}
	if (unit == 0) {
		return CL_FATAL;
	}
	store->application_count = application_count;
	uint32_t total = lay_out_partitions(store, sizes, application_count);
	store->layout.log_sectors = LOG_SECTORS;
	store->layout.spares = SPARE_SECTORS;
	store->layout.staging_size = STAGING_SIZE;
	store->layout.index_entries = INDEX_ENTRIES;
	store->layout.allowance = ALLOWANCE;
	store->layout.capacity = 0;
	uint32_t page = sector_size - round_up(PAGE_HEADER, unit) - CONFIRMATIONS * round_up(CONFIRMATION, unit);
	store->flash.sector_size = sector_size;
	store->flash.program_unit = unit;
	store->flash.kind = (uint8_t)kind;
	store->flash.erase_value = FLASH_ERASED;
	store->flash.sector_count = (total + page - 1u) / page + store->layout.spares + store->layout.log_sectors;
	if (store->flash.sector_count > store->region_sectors) {
		return CL_FATAL;
	}
	store->flash.read = flash_read;
	store->flash.program = flash_program;
	store->flash.erase = kind == CL_OVERWRITE_MEMORY ? NULL : flash_erase;
	store->flash.ctx = store;
	store->generation = 1;
	return cl_tfm_journal_status(store, cl_journal_open(&store->journal, &store->flash, &store->layout));
}

void cl_tfm_store_wipe(cl_tfm_store *store)
{
	memset(&store->work, 0, sizeof store->work);
}

void cl_tfm_store_restart(cl_tfm_store *store)
{
	store->is_down = true;
}

cl_status cl_tfm_hal_init(cl_hal *hal, cl_tfm_store *store, uint32_t application)
{
	memset(hal, 0, sizeof *hal);
	if (application >= store->application_count) {
		return CL_FATAL;
	}
	hal->store = store;
	hal->work = &store->work;
	hal->application = application;
	hal->partition_size = store->layout.partition_sizes[CL_TFM_PARTITIONS_PER_APPLICATION * application];
	hal->generation = store->generation;
#ifdef CL_TFM_TEST_HOOKS
	/* The Python VM's default seed. */
	static const char seed[] = "cardlang-test-drbg";
	memcpy(hal->seed, seed, sizeof seed - 1);
	hal->seed_length = (uint32_t)(sizeof seed - 1);
#endif
	return cl_tfm_load_key_map(hal);
}

cl_status cl_tfm_recover(cl_hal *hal)
{
	cl_tfm_store *store = hal->store;
	if (store->is_down) {
		store->is_down = false;
		TRY(cl_tfm_journal_status(store, cl_journal_open(&store->journal, &store->flash, &store->layout)));
		store->generation++;
	}
	if (hal->generation == store->generation) {
		return CL_OK;
	}
	hal->generation = store->generation;
	hal->in_transaction = false;
	hal->update.is_open = false;
	cl_tfm_drop_volatile_keys(hal);
	return cl_tfm_load_key_map(hal);
}

/* Writes the zeros of the store's chunk over length bytes of a partition from offset, as one update. */
static cl_status write_zeros(cl_tfm_store *store, uint32_t partition, uint32_t offset, const uint8_t *zeros,
			     uint32_t length)
{
	TRY(cl_tfm_journal_status(store, cl_journal_update_begin(&store->journal, partition, offset, length)));
	TRY(cl_tfm_journal_status(store, cl_journal_update_write(&store->journal, offset, zeros, length)));
	return cl_tfm_journal_status(store, cl_journal_update_end(&store->journal));
}

cl_status cl_tfm_hal_clear(cl_hal *hal)
{
	cl_tfm_store *store = hal->store;
	uint32_t data = cl_tfm_data_partition(hal);
	uint32_t step = cl_tfm_minimum(CL_TFM_CHUNK, cl_journal_atomic_capacity(&store->journal));
	TRY(cl_tfm_recover(hal));
	if (hal->in_transaction || hal->update.is_open || step == 0) {
		return CL_FATAL;
	}
	memset(store->work.chunk, 0, sizeof store->work.chunk);
	/* First: not installed, and no keys. */
	TRY(write_zeros(store, data + 1u, 0, store->work.chunk, CL_TFM_META_SIZE));
	for (uint32_t offset = 0; offset < hal->partition_size; offset += step) {
		TRY(write_zeros(store, data, offset, store->work.chunk,
				cl_tfm_minimum(hal->partition_size - offset, step)));
	}
	cl_tfm_drop_volatile_keys(hal);
	/* No keys: the sweep destroys them all. */
	return cl_tfm_load_key_map(hal);
}

cl_status cl_tfm_install_read(cl_hal *hal, bool *installed, uint8_t identity[CL_TFM_IDENTITY])
{
	uint8_t record[CL_TFM_RECORD];
	TRY(cl_tfm_recover(hal));
	TRY(cl_tfm_journal_status(hal->store, cl_journal_read(&hal->store->journal, cl_tfm_key_map_partition(hal),
							      CL_TFM_MAP_SIZE, record, sizeof record)));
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
	TRY(cl_tfm_recover(hal));
	if (hal->in_transaction || hal->update.is_open) {
		return CL_FATAL;
	}
	memcpy(record + RECORD_IDENTITY, identity, CL_TFM_IDENTITY);
	TRY(cl_tfm_journal_status(store, cl_journal_update_begin(&store->journal, cl_tfm_key_map_partition(hal),
								 CL_TFM_MAP_SIZE, sizeof record)));
	TRY(cl_tfm_journal_status(store,
				  cl_journal_update_write(&store->journal, CL_TFM_MAP_SIZE, record, sizeof record)));
	return cl_tfm_journal_status(store, cl_journal_update_end(&store->journal));
}
