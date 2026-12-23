/*
 * RTE_Device.h - the UARTs of the non-secure side on Makerdiary's nRF54L15 Connect Kit.
 *
 * The kit's interface MCU bridges only UARTE30, on P0.00 (TX) and P0.01 (RX), to USB. So the non-secure bridge runs on
 * UARTE30, and the secure side has no UART (ports/tfm/upstream/build.sh). TF-M 2.3.1's nRF54L15-DK target also gives
 * UARTE30 flow control on P0.02 and P0.03, which are the kit's LED and button. Without flow control, they're left out
 * here. ports/tfm/upstream/build.sh puts this header before the platform's, on the non-secure side only.
 */
#ifndef __RTE_DEVICE_H
#define __RTE_DEVICE_H

/* Kept as the platform has it: on the kit, these pins reach only the headers. */
#define RTE_USART20 1
#define RTE_USART20_PINS                                                                                               \
	{                                                                                                              \
		NRF_PSEL(UART_TX, 0, 36),                                                                              \
		NRF_PSEL(UART_RX, 0, 37),                                                                              \
		NRF_PSEL(UART_RTS, 0, 38),                                                                             \
		NRF_PSEL(UART_CTS, 0, 39),                                                                             \
	}

#define RTE_USART30 1
#define RTE_USART30_PINS                                                                                               \
	{                                                                                                              \
		NRF_PSEL(UART_TX, 0, 0),                                                                               \
		NRF_PSEL(UART_RX, 0, 1),                                                                               \
	}

#define RTE_FLASH0 1

#endif
