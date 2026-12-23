/*
 * main.c - the non-secure application on Zephyr: the bridge (../bridge/bridge.c), with its UART through Zephyr's
 * asynchronous API.
 *
 * The receiver never stops: the driver fills one buffer while the other waits, and what arrives goes to a ring that
 * holds a whole frame, so nothing is lost while the bridge is busy with a call.
 */
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/ring_buffer.h>

#include "bridge.h"

#define RX_BUFFERS     2u
#define RX_BUFFER_SIZE 256u
/* Microseconds without a byte, after which the driver hands over what a buffer has so far. */
#define RX_IDLE        1000
/* The bridge's longest frame is its request buffer and its head (cardlang_tfm.h), just over 3 KiB. */
#define RING_SIZE      4096

static const struct device *const UART = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

static uint8_t rx_buffers[RX_BUFFERS][RX_BUFFER_SIZE];
static uint32_t rx_next;

RING_BUF_DECLARE(received, RING_SIZE);
static K_SEM_DEFINE(arrived, 0, 1);
static K_SEM_DEFINE(sent, 0, 1);

static uint8_t *next_buffer(void)
{
	uint8_t *buffer = rx_buffers[rx_next];

	rx_next = (rx_next + 1u) % RX_BUFFERS;
	return buffer;
}

static void start_receiver(void)
{
	(void)uart_rx_enable(UART, next_buffer(), RX_BUFFER_SIZE, RX_IDLE);
}

static void on_uart(const struct device *device, struct uart_event *event, void *context)
{
	(void)context;
	switch (event->type) {
	case UART_RX_RDY:
		(void)ring_buf_put(&received, event->data.rx.buf + event->data.rx.offset, event->data.rx.len);
		k_sem_give(&arrived);
		break;
	case UART_RX_BUF_REQUEST:
		(void)uart_rx_buf_rsp(device, next_buffer(), RX_BUFFER_SIZE);
		break;
	case UART_RX_DISABLED:
		/* An error on the line stops the receiver. */
		start_receiver();
		break;
	case UART_TX_DONE:
	case UART_TX_ABORTED:
		k_sem_give(&sent);
		break;
	default:
		break;
	}
}

void cl_bridge_receive(uint8_t *destination, uint32_t length)
{
	for (uint32_t done = 0; done < length;) {
		uint32_t taken = ring_buf_get(&received, destination + done, length - done);

		done += taken;
		if (taken == 0u) {
			(void)k_sem_take(&arrived, K_FOREVER);
		}
	}
}

void cl_bridge_send(const uint8_t *source, uint32_t length)
{
	if (uart_tx(UART, source, length, SYS_FOREVER_US) == 0) {
		(void)k_sem_take(&sent, K_FOREVER);
	}
}

int main(void)
{
	(void)uart_callback_set(UART, on_uart, NULL);
	start_receiver();
	cl_bridge_run();
}
