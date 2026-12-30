/* A stand-in for Zephyr's header: what ports/tfm/shell/ uses of it. */
#ifndef STAND_IN_ZEPHYR_BASE64_H
#define STAND_IN_ZEPHYR_BASE64_H

#include <stddef.h>
#include <stdint.h>

int base64_encode(uint8_t *text, size_t size, size_t *text_length, const uint8_t *data, size_t length);

#endif
