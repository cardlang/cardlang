/*
 * tfm_internal.h - what the files of the TF-M HAL share (hal_tfm.h): the store and its flash in tfm_store.c, storage in
 * tfm_storage.c, the key map and keys in tfm_keys.c, inputs, results and one-shot cryptography in tfm_crypto.c,
 * multi-part operations in tfm_operations.c, and randomness and the test hooks in tfm_random.c.
 *
 * It follows the host HAL (ports/host/hal) wherever the two can agree, so that vm/c/test/hal_check.c gives the same
 * report on both.
 */
#ifndef CL_TFM_INTERNAL_H
#define CL_TFM_INTERNAL_H

#include <limits.h>

#include "hal_tfm.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		cl_status status_ = (call);                                                                            \
		if (status_ != CL_OK) {                                                                                \
			return status_;                                                                                \
		}                                                                                                      \
	} while (0)

#define CL_TFM_ECDSA PSA_ALG_DETERMINISTIC_ECDSA(PSA_ALG_SHA_256)
#define CL_TFM_HMAC  PSA_ALG_HMAC(PSA_ALG_SHA_256)

/* Each application has two journal partitions: its data, then its key map and install record. */
#define CL_TFM_PARTITIONS_PER_APPLICATION 2u
#define CL_TFM_MAP_SIZE                   (CL_TFM_PERSISTENT_KEYS * CL_TFM_MAP_ENTRY)
/* The second journal partition: the key map, then the install record. */
#define CL_TFM_META_SIZE                  (CL_TFM_MAP_SIZE + CL_TFM_RECORD)

/* A P-256 scalar is generated from this many random bytes (the Python VM's). */
#define CL_TFM_SCALAR_SOURCE 40u
#define CL_TFM_SCALAR        32u

static inline uint32_t cl_tfm_minimum(uint32_t first, uint32_t second)
{
	return first < second ? first : second;
}

/* The places of a 32-bit number's bytes, from the lowest. The byte at place i is shifted by i bytes. */
enum {
	CL_TFM_SECOND = 1,
	CL_TFM_THIRD = 2,
	CL_TFM_FOURTH = 3
};

static inline void cl_tfm_put_le32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[CL_TFM_SECOND] = (uint8_t)(value >> (CL_TFM_SECOND * CHAR_BIT));
	bytes[CL_TFM_THIRD] = (uint8_t)(value >> (CL_TFM_THIRD * CHAR_BIT));
	bytes[CL_TFM_FOURTH] = (uint8_t)(value >> (CL_TFM_FOURTH * CHAR_BIT));
}

static inline uint32_t cl_tfm_get_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[CL_TFM_SECOND] << (CL_TFM_SECOND * CHAR_BIT)) |
	       ((uint32_t)bytes[CL_TFM_THIRD] << (CL_TFM_THIRD * CHAR_BIT)) |
	       ((uint32_t)bytes[CL_TFM_FOURTH] << (CL_TFM_FOURTH * CHAR_BIT));
}

/* The journal partitions of the HAL's application: its data, and its key map with its install record. */
static inline uint32_t cl_tfm_data_partition(const cl_hal *hal)
{
	return CL_TFM_PARTITIONS_PER_APPLICATION * hal->application;
}

static inline uint32_t cl_tfm_key_map_partition(const cl_hal *hal)
{
	return CL_TFM_PARTITIONS_PER_APPLICATION * hal->application + 1u;
}

/** A journal status as a HAL status. Anything but OK, TXN_CAPACITY and COMMIT_FAILED stops the flash. */
cl_status cl_tfm_journal_status(cl_tfm_store *store, cl_journal_status status);

/** After a power cut the device starts again: the journal recovers, and what was in RAM is gone (HAL-6, VEX-43). */
cl_status cl_tfm_recover(cl_hal *hal);

/** The key map as committed: the persistent keys, the committed slots, then the sweep. */
cl_status cl_tfm_load_key_map(cl_hal *hal);

/** Destroys every backend key of the application that the committed key map doesn't name. */
void cl_tfm_sweep(cl_hal *hal);

/** Destroys the volatile and command keys. */
void cl_tfm_drop_volatile_keys(cl_hal *hal);

/** The key with the identifier, or NULL. */
cl_tfm_key *cl_tfm_find_key(cl_hal *hal, uint32_t id);

/** The key with the serial, or NULL once it's deleted. */
cl_tfm_key *cl_tfm_find_key_by_serial(cl_hal *hal, uint32_t serial);

/** A small input whole: its pointer, or read from persistent storage into the HAL's memory at slot (HAL-11). */
cl_status cl_tfm_read_input(cl_hal *hal, const cl_in *input, unsigned slot, const uint8_t **bytes);

/** Where the bytes of an input go, a chunk at a time: a PSA operation's update. */
typedef psa_status_t (*cl_tfm_sink)(void *operation, const uint8_t *bytes, size_t length);

/** The bytes [from, from + length) of an input, a chunk at a time, to a sink. */
cl_status cl_tfm_feed(cl_hal *hal, const cl_in *input, uint32_t from, uint32_t length, cl_tfm_sink sink,
		      void *operation);

/** The sinks of a hash and of a MAC. */
psa_status_t cl_tfm_hash_sink(void *operation, const uint8_t *bytes, size_t length);
psa_status_t cl_tfm_mac_sink(void *operation, const uint8_t *bytes, size_t length);

/** Writes a computed result into an output, its capacity checked last (HAL-10). written may be NULL. */
cl_status cl_tfm_write_result(const cl_out *output, const uint8_t *source, uint32_t length, uint32_t *written);

/** Whether signature is an ECDSA signature by key of hash. A bad one isn't an error (BP-29). */
cl_status cl_tfm_verify_hash(cl_hal *hal, const cl_tfm_key *key, const uint8_t *hash, uint32_t length,
			     const cl_in *signature, bool *valid);

/** Whether a 32-byte big-endian number is a P-256 private scalar: from 1 to n - 1. */
bool cl_tfm_is_scalar(const uint8_t number[CL_TFM_SCALAR]);

#ifdef CL_TFM_TEST_HOOKS
/** length bytes of the deterministic generator (HAL-31). */
cl_status cl_tfm_generate(cl_hal *hal, uint8_t *destination, uint32_t length);

/** d = 1 + (x mod (n - 1)) for a 40-byte big-endian x, as the host HAL and the Python VM make a P-256 scalar. */
void cl_tfm_reduce_scalar(const uint8_t source[CL_TFM_SCALAR_SOURCE], uint8_t reduced[CL_TFM_SCALAR]);
#endif

#endif
