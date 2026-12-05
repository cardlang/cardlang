/*
 * A stand-in for TF-M's psa/service.h, so that tests/c_style.py can check the partitions without TF-M: the
 * declarations of the PSA Service API that they use, as the PSA Firmware Framework defines them.
 */
#ifndef PSA_SERVICE_H
#define PSA_SERVICE_H

#include <stddef.h>
#include <stdint.h>

#include "psa/client.h"

#define PSA_MAX_IOVEC 4u
#define PSA_WAIT_ANY  0xFFFFFFFFu
#define PSA_BLOCK     0x80000000u
#ifndef PSA_ERROR_PROGRAMMER_ERROR
#define PSA_ERROR_PROGRAMMER_ERROR ((psa_status_t)-129)
#endif

typedef uint32_t psa_signal_t;

typedef struct {
	int32_t type;
	psa_handle_t handle;
	int32_t client_id;
	void *rhandle;
	size_t in_size[PSA_MAX_IOVEC];
	size_t out_size[PSA_MAX_IOVEC];
} psa_msg_t;

psa_signal_t psa_wait(psa_signal_t signal_mask, uint32_t timeout);
psa_status_t psa_get(psa_signal_t signal, psa_msg_t *msg);
size_t psa_read(psa_handle_t msg_handle, uint32_t invec_idx, void *buffer, size_t num_bytes);
void psa_write(psa_handle_t msg_handle, uint32_t outvec_idx, const void *buffer, size_t num_bytes);
void psa_reply(psa_handle_t msg_handle, psa_status_t status);
_Noreturn void psa_panic(void);

#endif
