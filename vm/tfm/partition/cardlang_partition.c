/*
 * cardlang_partition.c - the CARDLANG secure partition.
 *
 * For now its service answers a ping, and runs the HAL check (vm/c/test/hal_check.h) on the HAL of TF-M, so that the
 * HAL can be compared with the host's before the VM moves in.
 */
#include <stddef.h>
#include <stdint.h>

#include "psa/service.h"
#include "psa_manifest/cardlang_partition.h"
#include "cardlang_tfm.h"
#include "hal_check.h"
#include "hal_tfm.h"

static cl_tfm_store store;
static cl_hal hal;
static char report[CARDLANG_TFM_MAX_MSG];

static psa_status_t ping(const psa_msg_t *msg)
{
    uint8_t buf[64];
    size_t n;

    if (msg->out_size[0] < sizeof CARDLANG_TFM_HELLO - 1u + msg->in_size[0] || msg->in_size[0] > sizeof buf) {
        return PSA_ERROR_BUFFER_TOO_SMALL;
    }
    n = psa_read(msg->handle, 0, buf, sizeof buf);
    psa_write(msg->handle, 0, CARDLANG_TFM_HELLO, sizeof CARDLANG_TFM_HELLO - 1u);
    psa_write(msg->handle, 0, buf, n);
    return PSA_SUCCESS;
}

static void restart(void *ctx)
{
    cl_tfm_store_restart((cl_tfm_store *)ctx);
}

/* A new device with one application of 4096 bytes, then the check. */
static psa_status_t hal_check(const psa_msg_t *msg)
{
    static const uint32_t sizes[1] = {4096};
    cl_hal_check_target t = {&hal, restart, &store};
    uint32_t n;

    if (cl_tfm_store_erase(&store) != CL_OK || cl_tfm_store_open(&store, sizes, 1) != CL_OK
        || cl_tfm_hal_init(&hal, &store, 0) != CL_OK) {
        return PSA_ERROR_STORAGE_FAILURE;
    }
    n = cl_hal_check(&t, report, sizeof report);
    if (n == 0 || msg->out_size[0] < n) {
        return PSA_ERROR_BUFFER_TOO_SMALL;
    }
    psa_write(msg->handle, 0, report, n);
    return PSA_SUCCESS;
}

static psa_status_t serve(const psa_msg_t *msg)
{
    switch (msg->type) {
    case CARDLANG_TFM_PING:
        return ping(msg);
    case CARDLANG_TFM_HAL_CHECK:
        return hal_check(msg);
    default:
        return PSA_ERROR_NOT_SUPPORTED;
    }
}

void cardlang_partition_main(void)
{
    psa_msg_t msg;

    for (;;) {
        psa_signal_t signals = psa_wait(PSA_WAIT_ANY, PSA_BLOCK);
        if (signals & CARDLANG_SERVICE_SIGNAL) {
            if (psa_get(CARDLANG_SERVICE_SIGNAL, &msg) == PSA_SUCCESS) {
                psa_reply(msg.handle, serve(&msg));
            }
        }
    }
}
