/*
 * cardlang_partition.c - the CARDLANG secure partition.
 *
 * For now an empty service: it answers a ping, so the build, the manifest and the call path from the non-secure
 * world can be checked on QEMU before the VM moves in.
 */
#include <stddef.h>
#include <stdint.h>

#include "psa/service.h"
#include "psa_manifest/cardlang_partition.h"
#include "cardlang_tfm.h"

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

static psa_status_t serve(const psa_msg_t *msg)
{
    switch (msg->type) {
    case CARDLANG_TFM_PING:
        return ping(msg);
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
