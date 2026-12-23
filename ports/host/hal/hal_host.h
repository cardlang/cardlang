/*
 * hal_host.h - the host (PC) HAL for tests: the definition of struct cl_hal, and the platform-side calls a
 * loader makes. It follows vm/hal.md and mirrors the Python VM's test HAL, src/cardlang/pyvm/hal.py:
 * - persistent storage with atomic updates, transactions, recovery and the interrupt hook (HAL-15 to HAL-20);
 * - the key store, whose persistent keys join transactions (HAL-21 to HAL-23);
 * - every cryptographic operation, through Mbed TLS's PSA Crypto API, and the deterministic generator of the
 *   test hook (HAL-28, HAL-31);
 * - the fictional resources of the test-only catalog (V-33).
 *
 * Keys are kept as raw material and imported into PSA, as volatile keys, only for the length of one call. So a
 * transaction's snapshot of the key store is a plain copy, and every backend computes with the same keys.
 *
 * Storage is in RAM, or, after cl_host_use_journal, in the storage journal (ports/journal/README.md) on a flash device
 * the HAL simulates in RAM. Then the partition is the journal's first partition, and the persistent keys its second,
 * the key map, so they commit and roll back with the data. The test hook's power cut stops the flash at the n-th commit
 * program, and the next HAL call recovers the journal, as a device does when it starts again.
 */
#ifndef CL_HAL_HOST_H
#define CL_HAL_HOST_H

#include "cl_hal.h"
#include "cl_hal_test.h"
#include "cl_journal.h"

/* The application's persistent partition (HAL-15). */
#define CL_HOST_PARTITION       65536u
/* The largest destination of one atomic update (HAL-17). */
#define CL_HOST_ATOMIC          4096u
/* Bytes of pending writes a transaction can hold (HAL-19). */
#define CL_HOST_TXN             65536u
/* Persistent keys, and volatile and command keys together (BP-25). */
#define CL_HOST_PERSISTENT_KEYS 8u
#define CL_HOST_VOLATILE_KEYS   4u
/* The HAL's own memory for one result (HAL-11, HAL-13). */
#define CL_HOST_SCRATCH         0x11000u
/* The test-only catalog's resources. */
#define CL_HOST_RESOURCES       4u
/* The simulated flash, for the journal. */
#define CL_HOST_FLASH_SECTOR    4096u
#define CL_HOST_FLASH_SECTORS   32u
/* A persistent key in the journal's key map. */
#define CL_HOST_KEY_MAP_ENTRY   80u
/* The longest key material: an uncompressed point. */
#define CL_HOST_MATERIAL        65u
/* The longest seed of the deterministic generator. */
#define CL_HOST_SEED            64u
/* The inputs that one call reads whole. */
#define CL_HOST_INPUTS          3u

typedef struct {
	bool used;
	/* A cl_key_type and a cl_key_storage. */
	uint8_t type;
	uint8_t storage;
	uint8_t material_length;
	uint32_t id;
	/* Which key this is, so that an operation notices its key's deletion. */
	uint32_t serial;
	/* AES or HMAC bytes, a big-endian P-256 scalar, or an uncompressed point. */
	uint8_t material[CL_HOST_MATERIAL];
} cl_host_key;

/* A resource of the test-only catalog. */
typedef struct {
	bool used;
	uint32_t id;
	uint32_t kind;
	uint32_t value;
} cl_host_resource;

struct cl_hal {
	uint8_t partition[CL_HOST_PARTITION];
	/* The active transaction's view of the partition. */
	uint8_t shadow[CL_HOST_PARTITION];
	bool partition_exists;
	bool in_transaction;
	/* The test hook: the commit to cut the power at (1 = the next), or 0. */
	uint32_t cut_at_commit;
	uint32_t partition_size;
	uint32_t pending_bytes;
	struct {
		bool is_open;
		uint32_t offset;
		uint32_t length;
		uint8_t data[CL_HOST_ATOMIC];
	} update;
	/* The deterministic generator of the test hook (HAL-31). */
	uint8_t seed[CL_HOST_SEED];
	uint32_t seed_length;
	uint32_t counter;
	cl_host_key persistent_keys[CL_HOST_PERSISTENT_KEYS];
	cl_host_key volatile_keys[CL_HOST_VOLATILE_KEYS];
	/* The persistent keys as they were when the transaction began. */
	cl_host_key saved_keys[CL_HOST_PERSISTENT_KEYS];
	uint32_t last_serial;
	cl_host_resource resources[CL_HOST_RESOURCES];
	/* Persistent inputs, read whole. */
	uint8_t inputs[CL_HOST_INPUTS][CL_HOST_PARTITION];
	/* A result, before it is written (HAL-8, HAL-13). */
	uint8_t result[CL_HOST_SCRATCH];
	/* Storage in the journal, after cl_host_use_journal. When the flash stopped, the next call recovers. */
	bool uses_journal;
	bool is_down;
	cl_journal journal;
	cl_flash flash;
	cl_journal_layout layout;
	uint8_t flash_memory[CL_HOST_FLASH_SECTOR * CL_HOST_FLASH_SECTORS];
};

/*
 * The host's operation context (HAL-27) is a PSA hash or MAC operation and its bookkeeping. The build passes one
 * CL_HAL_OP_CTX_SIZE to the VM and the HAL; host_operations.c checks that it is large enough. This is its actual size.
 */
uint32_t cl_host_op_size(void);

/* The platform's loader, not the VM's calls. */

/** Sets up a HAL. False if the crypto library can't start. */
bool cl_host_hal_init(cl_hal *hal);

/** Keeps storage in the journal, on a simulated flash. Before loading. */
void cl_host_use_journal(cl_hal *hal);

/** With the journal: the device starts again, and the next call recovers from the flash. */
void cl_host_restart(cl_hal *hal);

/** Creates the application's partition, of size bytes, which reads as zero. */
void cl_host_create_partition(cl_hal *hal, uint32_t size);

/** Deletes the application's partition, and its persistent keys. */
void cl_host_delete_partition(cl_hal *hal);

#endif
