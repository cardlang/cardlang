/* A stand-in for Zephyr's header: what ports/tfm/shell/ uses of it. */
#ifndef STAND_IN_ZEPHYR_BYTEORDER_H
#define STAND_IN_ZEPHYR_BYTEORDER_H

#include <stdint.h>

uint32_t sys_get_be32(const uint8_t bytes[4]);

#endif
