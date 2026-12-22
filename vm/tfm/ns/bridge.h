/*
 * bridge.h - the non-secure bridge (bridge.c), and the UART it needs from the platform's side: uart_cmsis.c on TF-M's
 * own test application, and ../ncs/src/main.c on Zephyr.
 */
#ifndef CL_BRIDGE_H
#define CL_BRIDGE_H

#include <stdint.h>

/* Sends the ready frame, then answers request frames forever. The UART must be able to receive. */
__attribute__((noreturn)) void cl_bridge_run(void);

/*
 * Waits for length bytes. A UART may lose what arrives between two receives, so the bridge takes a frame in as few as
 * it can, and the host pauses between them (tfm_bridge.py).
 */
void cl_bridge_receive(uint8_t *destination, uint32_t length);

/* Returns once the bytes are sent, or need the source no longer. */
void cl_bridge_send(const uint8_t *source, uint32_t length);

#endif
