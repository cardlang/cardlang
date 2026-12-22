/*
 * uart_cmsis.c - the bridge's UART through the platform's CMSIS driver, and the bridge's thread: the one that TF-M's
 * non-secure test application starts (app_broker, in tf-m-tests).
 *
 * The driver takes each receive's bytes in one transfer. On a real UART (Nordic's driver), bytes that arrive between
 * two receives are lost. On QEMU nothing is.
 */
#include <stdint.h>

#include "Driver_USART.h"
#include "target_cfg.h"
#include "test_app.h"
#include "bridge.h"

/* NOLINTNEXTLINE(readability-identifier-naming): the platform names its UART's driver. */
extern ARM_DRIVER_USART NS_DRIVER_STDIO;
#define UART NS_DRIVER_STDIO

void cl_bridge_receive(uint8_t *destination, uint32_t length)
{
	(void)UART.Receive(destination, length);
}

void cl_bridge_send(const uint8_t *source, uint32_t length)
{
	(void)UART.Send(source, length);
	while (UART.GetStatus().tx_busy) {
	}
}

__attribute__((noreturn)) void test_app(void *argument)
{
	(void)argument;
	(void)UART.Control(ARM_USART_CONTROL_RX, 1);
	cl_bridge_run();
}
