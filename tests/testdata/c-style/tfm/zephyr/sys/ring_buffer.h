/*
 * A stand-in for Zephyr's zephyr/sys/ring_buffer.h, so that tests/c_style.py can check ports/tfm/ncs/ without Zephyr: the
 * names it uses, with their types.
 */
#ifndef ZEPHYR_SYS_RING_BUFFER_H
#define ZEPHYR_SYS_RING_BUFFER_H

#include <stdint.h>

struct ring_buf {
	uint32_t size;
};

#define RING_BUF_DECLARE(name, bytes) static struct ring_buf name = {bytes}

uint32_t ring_buf_put(struct ring_buf *buf, const uint8_t *data, uint32_t size);
uint32_t ring_buf_get(struct ring_buf *buf, uint8_t *data, uint32_t size);

#endif
