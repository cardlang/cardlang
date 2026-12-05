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
/* A request frame's head after the magic: the type and the request's length. */
#define REQUEST_HEAD  3u
/* The vectors of a call: the request in, then the response and the result out. */
#define IN_VECTORS    1u
#define OUT_VECTORS   2u

/* The bytes of a request frame's head after the magic. */
enum {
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

/* Reads up to the next frame's magic, skipping anything else, then its header. */
static void receive_header(uint8_t *type, uint32_t *length)
{
	uint8_t byte = 0;
	uint8_t head[REQUEST_HEAD];

	for (;;) {
		receive(&byte, 1);
		if (byte != CARDLANG_BRIDGE_MAGIC0) {
			continue;
		}
		receive(&byte, 1);
		if (byte == CARDLANG_BRIDGE_MAGIC1) {
			break;
		}
	}
	receive(head, sizeof head);
	*type = head[REQUEST_TYPE];
	*length = ((uint32_t)head[REQUEST_LENGTH_HIGH] << CHAR_BIT) | head[REQUEST_LENGTH_LOW];
}

/* Reads and drops a request that is too long, so that the next frame is read from its start. */
static void drain(uint32_t length)
{
	for (uint32_t index = 0; index < length; index++) {
		receive(request, 1);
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
