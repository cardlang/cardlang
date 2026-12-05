/*
 * A stand-in for CMSIS's Driver_USART.h, so that tests/c_style.py can check the bridge without TF-M: the parts of the
 * UART driver that it uses.
 */
#ifndef DRIVER_USART_H
#define DRIVER_USART_H

#include <stdint.h>

#define ARM_USART_CONTROL_RX 0x16u

typedef struct {
	uint32_t tx_busy : 1;
	uint32_t rx_busy : 1;
} ARM_USART_STATUS;

typedef struct {
	int32_t (*Send)(const void *data, uint32_t num);
	int32_t (*Receive)(void *data, uint32_t num);
	int32_t (*Control)(uint32_t control, uint32_t arg);
	ARM_USART_STATUS (*GetStatus)(void);
} ARM_DRIVER_USART;

#endif
