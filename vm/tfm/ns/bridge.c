/*
 * bridge.c - the non-secure bridge: it reads request frames from the UART, makes each a call to the CARDLANG
 * partition, and writes back the response frame (cardlang_tfm.h).
 *
 * It's the thread that TF-M's non-secure test application starts (app_broker, in tf-m-tests).
 */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include "Driver_USART.h"
#include "target_cfg.h"
#include "psa/client.h"
#include "psa_manifest/sid.h"
#include "test_app.h"
#include "cardlang_tfm.h"

/* NOLINTNEXTLINE(readability-identifier-naming): the platform names its UART's driver. */
extern ARM_DRIVER_USART NS_DRIVER_STDIO;
#define UART NS_DRIVER_STDIO

/* A response frame's head: the magic, the status, the response's length and the result's (cardlang_tfm.h). */
#define RESPONSE_HEAD 9u
/* A request frame's head: the magic, the type and the request's length. */
#define REQUEST_HEAD  5u
/* The vectors of a call: the request in, then the response and the result out. */
#define IN_VECTORS    1u
#define OUT_VECTORS   2u

/* The bytes of a request frame's head. */
enum {
	REQUEST_MAGIC0,
	REQUEST_MAGIC1,
	REQUEST_TYPE,
	REQUEST_LENGTH_HIGH,
	REQUEST_LENGTH_LOW
};

/* The places of a 32-bit number's bytes, from the lowest. The byte at place i is shifted by i bytes. */
enum {
	SECOND = 1,
	THIRD = 2,
	FOURTH = 3
};

static uint8_t request[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];
static uint8_t response[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];
static uint8_t result[CARDLANG_TFM_RESULT];

/*
 * Each receive takes its bytes in one transfer. On a real UART (Nordic's driver), bytes that arrive between two
 * receives are lost, so a frame is read in two receives, its head then its request, and the host pauses between the
 * two (tfm_bridge.py). On QEMU nothing is lost either way.
 */
static void receive(uint8_t *destination, uint32_t length)
{
	if (length != 0u) {
		(void)UART.Receive(destination, length);
	}
}

static void send(const uint8_t *source, uint32_t length)
{
	if (length != 0u) {
		(void)UART.Send(source, length);
		while (UART.GetStatus().tx_busy) {
		}
	}
}

static void send_response(psa_status_t status, const uint8_t *data, uint32_t data_length, const uint8_t *call_result,
			  uint32_t result_length)
{
	uint32_t code = (uint32_t)status;
	uint8_t head[RESPONSE_HEAD] = {CARDLANG_BRIDGE_MAGIC0,
				       CARDLANG_BRIDGE_MAGIC1,
				       (uint8_t)(code >> (FOURTH * CHAR_BIT)),
				       (uint8_t)(code >> (THIRD * CHAR_BIT)),
				       (uint8_t)(code >> (SECOND * CHAR_BIT)),
				       (uint8_t)code,
				       (uint8_t)(data_length >> CHAR_BIT),
				       (uint8_t)data_length,
				       (uint8_t)result_length};
	send(head, sizeof head);
	send(data, data_length);
	send(call_result, result_length);
}

/*
 * Reads a frame's head in one receive. If it doesn't open with the magic, the bytes are slid along one at a time until
 * it does: that skips stray bytes on the line, though a real UART may lose more of the frame doing so.
 */
static void receive_header(uint8_t *type, uint32_t *length)
{
	uint8_t head[REQUEST_HEAD];

	receive(head, sizeof head);
	while (head[REQUEST_MAGIC0] != CARDLANG_BRIDGE_MAGIC0 || head[REQUEST_MAGIC1] != CARDLANG_BRIDGE_MAGIC1) {
		for (uint32_t index = 1; index < sizeof head; index++) {
			head[index - 1u] = head[index];
		}
		receive(&head[sizeof head - 1u], 1);
	}
	*type = head[REQUEST_TYPE];
	*length = ((uint32_t)head[REQUEST_LENGTH_HIGH] << CHAR_BIT) | head[REQUEST_LENGTH_LOW];
}

/*
 * Reads and drops a request that is too long, so that the next frame is read from its start. On a real UART the gaps
 * between the pieces lose bytes, and the bridge then waits for more; the host never sends one (tfm_bridge.py).
 */
static void drain(uint32_t length)
{
	while (length != 0u) {
		uint32_t piece = length < sizeof request ? length : (uint32_t)sizeof request;

		receive(request, piece);
		length -= piece;
	}
}

/* The request's call to the partition, and its response frame. */
static void call_partition(uint8_t type, uint32_t length)
{
	psa_invec inputs[IN_VECTORS] = {{request, length}};
	psa_outvec outputs[OUT_VECTORS] = {{response, sizeof response}, {result, sizeof result}};
	psa_status_t status =
		psa_call(CARDLANG_SERVICE_HANDLE, (int32_t)type, inputs, IN_VECTORS, outputs, OUT_VECTORS);
	if (status == PSA_SUCCESS) {
		send_response(status, response, (uint32_t)outputs[0].len, result, (uint32_t)outputs[1].len);
	} else {
		send_response(status, NULL, 0, NULL, 0);
	}
}

__attribute__((noreturn)) void test_app(void *argument)
{
	(void)argument;
	(void)UART.Control(ARM_USART_CONTROL_RX, 1);
	send_response(PSA_SUCCESS, (const uint8_t *)CARDLANG_BRIDGE_READY, sizeof CARDLANG_BRIDGE_READY - 1u, NULL, 0);

	for (;;) {
		uint8_t type;
		uint32_t length;

		receive_header(&type, &length);
		if (length > sizeof request) {
			drain(length);
			send_response(PSA_ERROR_INVALID_ARGUMENT, NULL, 0, NULL, 0);
		} else {
			receive(request, length);
			call_partition(type, length);
		}
	}
}
