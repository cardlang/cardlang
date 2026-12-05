/*
 * byte_order.h - little-endian numbers in bytes, as the image, the stack and the VM's structs keep them (V-13). Every
 * multi-byte value is read and written a byte at a time, so that alignment and the target's byte order don't matter.
 *
 * The bytes are shifted one by one rather than in a loop: the interpreter reads its operands and cells through here,
 * and a loop made it 2% slower.
 */
#ifndef CL_BYTE_ORDER_H
#define CL_BYTE_ORDER_H

#include <limits.h>
#include <stdint.h>

/* The places of a 32-bit number's bytes, from the lowest. The byte at place i is shifted by i bytes. */
enum {
	CL_SECOND = 1,
	CL_THIRD = 2,
	CL_FOURTH = 3
};

static inline uint16_t cl_get_le16(const uint8_t *bytes)
{
	return (uint16_t)(bytes[0] | (bytes[CL_SECOND] << (CL_SECOND * CHAR_BIT)));
}

static inline uint32_t cl_get_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[CL_SECOND] << (CL_SECOND * CHAR_BIT)) |
	       ((uint32_t)bytes[CL_THIRD] << (CL_THIRD * CHAR_BIT)) |
	       ((uint32_t)bytes[CL_FOURTH] << (CL_FOURTH * CHAR_BIT));
}

static inline void cl_put_le32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[CL_SECOND] = (uint8_t)(value >> (CL_SECOND * CHAR_BIT));
	bytes[CL_THIRD] = (uint8_t)(value >> (CL_THIRD * CHAR_BIT));
	bytes[CL_FOURTH] = (uint8_t)(value >> (CL_FOURTH * CHAR_BIT));
}

#endif
