/*
 * bridge.c - the non-secure bridge: it reads request frames from the UART, makes each a call to the CARDLANG
 * partition, and writes back the response frame (cardlang_tfm.h).
 *
 * It's the thread that TF-M's non-secure test application starts (app_broker, in tf-m-tests).
 */
#include <stddef.h>
#include <stdint.h>

#include "Driver_USART.h"
#include "target_cfg.h"
#include "psa/client.h"
#include "psa_manifest/sid.h"
#include "test_app.h"
#include "cardlang_tfm.h"

extern ARM_DRIVER_USART NS_DRIVER_STDIO;
#define UART NS_DRIVER_STDIO

static uint8_t request[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];
static uint8_t response[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];
static uint8_t result[CARDLANG_TFM_RESULT];

static void receive(uint8_t *dst, uint32_t n)
{
    if (n != 0u) {
        (void)UART.Receive(dst, n);
    }
}

static void send(const uint8_t *src, uint32_t n)
{
    if (n != 0u) {
        (void)UART.Send(src, n);
        while (UART.GetStatus().tx_busy) {
        }
    }
}

static void send_response(psa_status_t status, const uint8_t *data, uint32_t n, const uint8_t *res, uint32_t m)
{
    uint32_t s = (uint32_t)status;
    uint8_t head[9] = {CARDLANG_BRIDGE_MAGIC0, CARDLANG_BRIDGE_MAGIC1,
                       (uint8_t)(s >> 24), (uint8_t)(s >> 16), (uint8_t)(s >> 8), (uint8_t)s,
                       (uint8_t)(n >> 8), (uint8_t)n, (uint8_t)m};
    send(head, sizeof head);
    send(data, n);
    send(res, m);
}

/* Reads up to the next frame's magic, skipping anything else, then its header. */
static void receive_header(uint8_t *type, uint32_t *n)
{
    uint8_t b = 0, head[3];

    for (;;) {
        receive(&b, 1);
        if (b != CARDLANG_BRIDGE_MAGIC0) {
            continue;
        }
        receive(&b, 1);
        if (b == CARDLANG_BRIDGE_MAGIC1) {
            break;
        }
    }
    receive(head, sizeof head);
    *type = head[0];
    *n = ((uint32_t)head[1] << 8) | head[2];
}

__attribute__((noreturn))
void test_app(void *argument)
{
    (void)argument;
    (void)UART.Control(ARM_USART_CONTROL_RX, 1);
    send_response(PSA_SUCCESS, (const uint8_t *)CARDLANG_BRIDGE_READY, sizeof CARDLANG_BRIDGE_READY - 1u, NULL, 0);

    for (;;) {
        uint8_t type;
        uint32_t n;
        psa_status_t status;

        receive_header(&type, &n);
        if (n > sizeof request) {
            /* Drain what the host sends, so the next frame is read from its start. */
            for (uint32_t i = 0; i < n; i++) {
                receive(request, 1);
            }
            send_response(PSA_ERROR_INVALID_ARGUMENT, NULL, 0, NULL, 0);
            continue;
        }
        receive(request, n);
        {
            psa_invec in[1] = {{request, n}};
            psa_outvec out[2] = {{response, sizeof response}, {result, sizeof result}};
            status = psa_call(CARDLANG_SERVICE_HANDLE, (int32_t)type, in, 1, out, 2);
            if (status == PSA_SUCCESS) {
                send_response(status, response, (uint32_t)out[0].len, result, (uint32_t)out[1].len);
            } else {
                send_response(status, NULL, 0, NULL, 0);
            }
        }
    }
}
