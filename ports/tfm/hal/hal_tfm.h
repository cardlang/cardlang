/*
 * hal_tfm.h - the HAL of the CARDLANG partition on TF-M (vm/hal.md), and the store its applications share.
 *
 * - Storage: the journal (ports/journal/README.md) on the CARDLANG_FLASH partition's flash region. Each application
 *   has two journal partitions: its data, and its key map (JNL-26) followed by its install record.
 * - Keys: PSA keys of TF-M's crypto service, whose material never enters this partition (HAL-21). Persistent keys are
 *   PSA persistent keys in a range of identifiers for each application, named by the key map, so they join
 *   transactions (HAL-24, JNL-26); volatile and command keys are PSA volatile keys.
 * - Cryptography and randomness: the crypto service, through the PSA Crypto API. Inputs go to it in chunks, so their
 *   size isn't bounded by its buffers.
 * - The test hooks (cl_hal_test.h), when built with CL_TFM_TEST_HOOKS: the deterministic generator of the host HAL
 *   (SHA-256 of the seed and a counter), which then also makes every key the HAL generates, and the power cut at a
 *   commit, which stops the flash as on the host.
 */
#ifndef CL_HAL_TFM_H
#define CL_HAL_TFM_H

#include "cl_hal.h"
#include "cl_hal_test.h"
#include "cl_journal.h"
#include "psa/crypto.h"

/* The most applications the store holds. */
#define CL_TFM_APPS            4u
/* Persistent keys, and volatile and command keys, of an application (BP-25). */
#define CL_TFM_PERSISTENT_KEYS 8u
#define CL_TFM_VOLATILE_KEYS   4u
/* Backend keys of an application: a transaction can replace every key. */
#define CL_TFM_SLOTS           (2u * CL_TFM_PERSISTENT_KEYS)
/* A key map entry: identifier, backend slot, type, used, a reserved byte. */
#define CL_TFM_MAP_ENTRY       8u
/* What an install record says is installed. */
#define CL_TFM_IDENTITY        32u
/* An install record: state, 7 reserved bytes, identity. */
#define CL_TFM_RECORD          (8u + CL_TFM_IDENTITY)
/* The first backend key identifier; each application has CL_TFM_SLOTS. */
#define CL_TFM_KEY_BASE        0x00C1A000u
/* The HAL's memory for one result, and for an input it needs whole. */
#define CL_TFM_SCRATCH         4096u
/* The most it sends the crypto service in one call. */
#define CL_TFM_CHUNK           512u
/* The test-only catalog's resources. */
#define CL_TFM_RESOURCES       4u
/* The longest seed of the deterministic generator. */
#define CL_TFM_SEED            64u
/* The inputs that one call reads whole, and how long each can be. */
#define CL_TFM_INPUTS          3u
#define CL_TFM_INPUT_BYTES     256u

/*
 * The HAL's memory for inputs and results, shared by every application: one of them runs at a time, and nothing in it
 * outlives a call of the HAL.
 */
typedef struct {
	/* Small inputs in persistent storage, read whole. */
	uint8_t inputs[CL_TFM_INPUTS][CL_TFM_INPUT_BYTES];
	uint8_t chunk[CL_TFM_CHUNK];
	/* A result, before it is written (HAL-8, HAL-13). */
	uint8_t result[CL_TFM_SCRATCH];
} cl_tfm_work;

/* What every application shares: the journal on the flash region, and the memory for inputs and results. */
typedef struct {
	cl_journal journal;
	cl_flash flash;
	cl_journal_layout layout;
	uint32_t application_count;
	uint32_t region_sectors;
	/* How many times the journal has been opened. */
	uint32_t generation;
	/* In a test or a demo build: the commit program to cut the power at (1 = the next), or 0. */
	uint32_t cut_at_commit;
	/* The flash stopped: the next call recovers, as the device does when it starts. */
	bool is_down;
	cl_tfm_work work;
} cl_tfm_store;

typedef struct {
	bool used;
	/* A cl_key_type and a cl_key_storage, and the backend slot of a persistent key. */
	uint8_t type;
	uint8_t storage;
	uint8_t backend_slot;
	/* A persistent key that the open transaction created. */
	bool is_new;
	uint32_t id;
	/* Which key this is, so that an operation notices its key's deletion. */
	uint32_t serial;
	psa_key_id_t backend_id;
} cl_tfm_key;

/* A resource of the test-only catalog. */
typedef struct {
	bool used;
	uint32_t id;
	uint32_t kind;
	uint32_t value;
} cl_tfm_resource;

struct cl_hal {
	cl_tfm_store *store;
	/* The store's. */
	cl_tfm_work *work;
	uint32_t application;
	uint32_t partition_size;
	uint32_t generation;
	bool in_transaction;
	struct {
		bool is_open;
		uint32_t offset;
		uint32_t length;
	} update;
	cl_tfm_key persistent_keys[CL_TFM_PERSISTENT_KEYS];
	cl_tfm_key volatile_keys[CL_TFM_VOLATILE_KEYS];
	/* The backend slots that the committed key map names. */
	bool committed_slots[CL_TFM_SLOTS];
	uint32_t last_serial;
#ifdef CL_TFM_TEST_HOOKS
	uint8_t seed[CL_TFM_SEED];
	uint32_t seed_length;
	uint64_t counter;
	cl_tfm_resource resources[CL_TFM_RESOURCES];
#endif
};

/**
 * Erases the whole region, or on overwrite memory writes the erased value over it: a new device. Only for tests: the
 * journal then formats it at the next open.
 */
cl_status cl_tfm_store_erase(cl_tfm_store *store);

/**
 * Opens the journal on the region, recovering it (JNL-22) or formatting a blank region (JNL-6), with one data
 * partition of sizes[i] bytes, one key map and one install record for each of application_count applications.
 */
cl_status cl_tfm_store_open(cl_tfm_store *store, const uint32_t *sizes, uint32_t application_count);

/** Binds a HAL to an application of an open store, loads its key map and sweeps its backend keys (JNL-26). */
cl_status cl_tfm_hal_init(cl_hal *hal, cl_tfm_store *store, uint32_t application);

/**
 * A new partition for the application (HAL-15): it isn't installed, its data reads as zero, and it has no keys. It
 * isn't atomic, but the install record goes first, so a clear that is cut short leaves the application not installed,
 * and the next install clears it again.
 */
cl_status cl_tfm_hal_clear(cl_hal *hal);

/**
 * The install record (VEX-43): whether the application is installed, and the identity it was installed with. The
 * write is one atomic update, and is the last step of an install. A record that is neither is CL_FATAL.
 */
cl_status cl_tfm_install_read(cl_hal *hal, bool *installed, uint8_t identity[CL_TFM_IDENTITY]);
cl_status cl_tfm_install_write(cl_hal *hal, const uint8_t identity[CL_TFM_IDENTITY]);

/**
 * Zeroes the memory for inputs and results, which may hold what an application read or decrypted. Only between calls of
 * the VM, and before another application's.
 */
void cl_tfm_store_wipe(cl_tfm_store *store);

/**
 * The device starts again: the next call of any HAL on the store recovers the journal, and what was in RAM is gone,
 * as after a power cut (HAL-6).
 */
void cl_tfm_store_restart(cl_tfm_store *store);

#endif
