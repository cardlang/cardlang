/*
 * host_internal.h - what the files of the host HAL share (hal_host.h): storage and the journal in host_storage.c, keys
 * in host_keys.c, inputs, results and one-shot cryptography in host_crypto.c, multi-part operations in
 * host_operations.c, and the generator and the test hooks in host_random.c.
 */
#ifndef CL_HOST_INTERNAL_H
#define CL_HOST_INTERNAL_H

#include "hal_host.h"
#include "psa/crypto.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		cl_status status_ = (call);                                                                            \
		if (status_ != CL_OK) {                                                                                \
			return status_;                                                                                \
		}                                                                                                      \
	} while (0)

#define CL_HOST_ECDSA PSA_ALG_DETERMINISTIC_ECDSA(PSA_ALG_SHA_256)
#define CL_HOST_HMAC  PSA_ALG_HMAC(PSA_ALG_SHA_256)

/** With the journal, after a power cut: the device starts again, and the journal recovers (HAL-6, VEX-43). */
cl_status cl_host_recover(cl_hal *hal);

/** A commit is happening: whether the test hook cuts the power at this one. */
bool cl_host_cuts_power(cl_hal *hal);

/** With the journal: persistent key index into the key map, as one update. */
cl_status cl_host_save_persistent_key(cl_hal *hal, unsigned index);

/** The key with the identifier, or NULL. */
cl_host_key *cl_host_find_key(cl_hal *hal, uint32_t id);

/** The key with the serial, or NULL once it's deleted. */
cl_host_key *cl_host_find_key_by_serial(cl_hal *hal, uint32_t serial);

/** Key material of a type as a PSA volatile key, for one use, which the caller destroys. */
psa_status_t cl_host_import_key(uint8_t type, const uint8_t *material, uint32_t length, psa_algorithm_t algorithm,
				psa_key_usage_t usage, psa_key_id_t *id);

/** The bytes of an input: its pointer, or a persistent input read whole into the HAL's memory at slot (HAL-11). */
cl_status cl_host_read_input(cl_hal *hal, const cl_in *input, unsigned slot, const uint8_t **bytes);

/** Writes a computed result into an output, its capacity checked last (HAL-10). written may be NULL. */
cl_status cl_host_write_result(const cl_out *output, const uint8_t *source, uint32_t length, uint32_t *written);

/** Whether signature is an ECDSA signature by key of data, or of its hash. A bad one isn't an error (BP-29). */
cl_status cl_host_verify(cl_hal *hal, const cl_host_key *key, bool hashed, const uint8_t *data, uint32_t length,
			 const cl_in *signature, bool *valid);

/** length bytes of the deterministic generator (HAL-31). */
cl_status cl_host_generate(cl_hal *hal, uint8_t *destination, uint32_t length);

#endif
