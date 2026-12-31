/*
 * A stand-in for TF-M's psa/client.h, so that tests/c_style.py can check the TF-M HAL without TF-M: the declarations
 * of the PSA Client API that the HAL uses, as the PSA Firmware Framework defines them.
 */
#ifndef PSA_CLIENT_H
#define PSA_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#include "psa/crypto.h"

#define PSA_ERROR_PROGRAMMER_ERROR   ((psa_status_t)-129)
#define PSA_ERROR_CONNECTION_REFUSED ((psa_status_t)-130)

typedef int32_t psa_handle_t;

typedef struct {
	const void *base;
	size_t len;
} psa_invec;

typedef struct {
	void *base;
	size_t len;
} psa_outvec;

uint32_t psa_framework_version(void);
uint32_t psa_version(uint32_t sid);
psa_status_t psa_call(psa_handle_t handle, int32_t type, const psa_invec *in_vec, size_t in_len, psa_outvec *out_vec,
		      size_t out_len);

#endif
