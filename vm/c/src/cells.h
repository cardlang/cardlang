/*
 * cells.h - the integer types of the bytecode, and their values in 32-bit cells (BC-3, BC-4).
 *
 * A cell holds a value of its type normalized: zero-extended for an unsigned type, sign-extended for a signed one.
 */
#ifndef CL_CELLS_H
#define CL_CELLS_H

#include <stdbool.h>
#include <stdint.h>

#define CL_BITS_PER_BYTE 8U
#define CL_CELL_BITS     32U

/* Type codes (BC-3). */
enum {
	CL_T_U8 = 0,
	CL_T_U16,
	CL_T_U32,
	CL_T_I8,
	CL_T_I16,
	CL_T_I32,
	CL_TYPE_COUNT
};

/* The width of each type in bytes. Static, so that the compiler knows the width of a type it knows. */
static const uint8_t CL_TYPE_WIDTHS[CL_TYPE_COUNT] = {
	[CL_T_U8] = sizeof(uint8_t), [CL_T_U16] = sizeof(uint16_t), [CL_T_U32] = sizeof(uint32_t),
	[CL_T_I8] = sizeof(int8_t),  [CL_T_I16] = sizeof(int16_t),  [CL_T_I32] = sizeof(int32_t),
};

static inline bool cl_is_signed_type(unsigned type)
{
	return type >= CL_T_I8;
}

/** The normalized cell of a value of type. */
static inline uint32_t cl_normalize(int64_t value, unsigned type)
{
	unsigned bits = CL_BITS_PER_BYTE * CL_TYPE_WIDTHS[type];
	uint64_t mask = bits == CL_CELL_BITS ? UINT32_MAX : ((1ull << bits) - 1u);
	uint64_t low = (uint64_t)value & mask;
	if (cl_is_signed_type(type) && bits < CL_CELL_BITS && (low >> (bits - 1)) & 1u) {
		low |= ~mask;
	}
	return (uint32_t)low;
}

/** The mathematical value of a normalized cell of type. */
static inline int64_t cl_value_of(uint32_t cell, unsigned type)
{
	return cl_is_signed_type(type) ? (int64_t)(int32_t)cell : (int64_t)cell;
}

/** Whether type can hold value. */
static inline bool cl_fits_type(int64_t value, unsigned type)
{
	unsigned bits = CL_BITS_PER_BYTE * CL_TYPE_WIDTHS[type];
	if (cl_is_signed_type(type)) {
		return value >= -(int64_t)(1ll << (bits - 1)) && value <= (int64_t)((1ll << (bits - 1)) - 1);
	}
	return value >= 0 && (uint64_t)value <= ((bits == CL_CELL_BITS) ? UINT32_MAX : ((1ull << bits) - 1u));
}

#endif
