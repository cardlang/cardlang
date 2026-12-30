/* A stand-in for Zephyr's header: what ports/tfm/shell/ uses of it. */
#ifndef STAND_IN_ZEPHYR_UTIL_H
#define STAND_IN_ZEPHYR_UTIL_H

#include <stddef.h>
#include <stdint.h>

#define IS_ENABLED(setting) 0
#define ARRAY_SIZE(array)   (sizeof(array) / sizeof((array)[0]))

size_t hex2bin(const char *hex, size_t hex_length, uint8_t *data, size_t size);

#endif
