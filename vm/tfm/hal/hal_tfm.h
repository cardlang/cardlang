/*
 * hal_tfm.h - the HAL of the CARDLANG partition on TF-M (vm/hal.md), and the store its applications share.
 *
 * - Storage: the storage journal (vm/journal.md) on the flash region of the CARDLANG_FLASH partition. Each application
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

#define CL_TFM_APPS 4u               /* applications the store holds */
#define CL_TFM_PKEYS 8u              /* persistent keys of an application (BP-25) */
#define CL_TFM_VKEYS 4u              /* volatile and command keys of an application (BP-25) */
#define CL_TFM_SLOTS (2u * CL_TFM_PKEYS)   /* backend keys of an application: a transaction can replace every key */
#define CL_TFM_MAP_ENTRY 8u          /* a key map entry: identifier, backend slot, type, used, a reserved byte */
#define CL_TFM_IDENTITY 32u          /* what an install record says is installed */
#define CL_TFM_RECORD (8u + CL_TFM_IDENTITY)   /* an install record: state, 7 reserved bytes, identity */
#define CL_TFM_KEY_BASE 0x00C1A000u  /* the first backend key identifier; each application has CL_TFM_SLOTS */
#define CL_TFM_SCRATCH 4096u         /* the HAL's memory for one result, and for an input it needs whole */
#define CL_TFM_CHUNK 512u            /* the most it sends the crypto service in one call */
#define CL_TFM_RESOURCES 4u          /* the test-only catalog's resources */

/* The store: the journal on the flash region, shared by every application. */
typedef struct {
    cl_journal journal;
    cl_flash flash;
    cl_journal_layout layout;
    uint32_t apps, region_sectors, generation;   /* generation: how many times the journal has been opened */
    uint32_t cut_at;                 /* the test hook: the commit program to cut the power at (1 = the next), or 0 */
    bool down;                       /* the flash stopped: the next call recovers, as the device does when it starts */
} cl_tfm_store;

typedef struct {
    bool used;
    uint8_t type, storage, slot;     /* cl_key_type, cl_key_storage; the backend slot of a persistent key */
    bool fresh;                      /* a persistent key the open transaction created */
    uint32_t id, serial;             /* serial: which key this is, so an operation notices its key's deletion */
    psa_key_id_t psa;
} cl_tfm_key;

struct cl_hal {
    cl_tfm_store *store;
    uint32_t app, size, generation;
    bool in_txn;
    struct { bool open; uint32_t off, len; } update;
    cl_tfm_key pkeys[CL_TFM_PKEYS], vkeys[CL_TFM_VKEYS];
    bool committed[CL_TFM_SLOTS];    /* the backend slots the committed key map names */
    uint32_t serial;
#ifdef CL_TFM_TEST_HOOKS
    uint8_t seed[64];
    uint32_t seed_len;
    uint64_t counter;
    struct { bool used; uint32_t id, kind, value; } res[CL_TFM_RESOURCES];
#endif
    uint8_t in[3][256];              /* small inputs in persistent storage, read whole */
    uint8_t chunk[CL_TFM_CHUNK];
    uint8_t out[CL_TFM_SCRATCH];     /* a result, before it is written (HAL-8, HAL-13) */
};

/* Erase the whole region: a new device. Only for tests: the journal then formats it at the next open. */
cl_status cl_tfm_store_erase(cl_tfm_store *st);

/* Open the journal on the region, recovering it (JNL-22) or formatting a blank region (JNL-6), with one data
 * partition of sizes[i] bytes, one key map and one install record for each of apps applications. */
cl_status cl_tfm_store_open(cl_tfm_store *st, const uint32_t *sizes, uint32_t apps);

/* Bind a HAL to application app of an open store, load its key map and sweep its backend keys (JNL-26). */
cl_status cl_tfm_hal_init(cl_hal *hal, cl_tfm_store *st, uint32_t app);

/* A new partition for the application (HAL-15): it isn't installed, its data reads as zero, and it has no keys. It
 * isn't atomic, but the install record goes first, so a clear that is cut short leaves the application not installed,
 * and the next install clears it again. */
cl_status cl_tfm_hal_clear(cl_hal *hal);

/* The install record (VEX-43): whether the application is installed, and the identity it was installed with. The
 * write is one atomic update, and is the last step of an install. A record that is neither is CL_FATAL. */
cl_status cl_tfm_install_read(cl_hal *hal, bool *installed, uint8_t identity[CL_TFM_IDENTITY]);
cl_status cl_tfm_install_write(cl_hal *hal, const uint8_t identity[CL_TFM_IDENTITY]);

/* Zero the HAL's memory for inputs and results, which may hold what an application read or decrypted. Only between
 * calls of the VM. */
void cl_tfm_hal_wipe(cl_hal *hal);

/* The device starts again: the next call of any HAL on the store recovers the journal, and what was in RAM is gone,
 * as after a power cut (HAL-6). */
void cl_tfm_store_restart(cl_tfm_store *st);

#endif
