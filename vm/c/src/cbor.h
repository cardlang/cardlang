/*
 * cbor.h - canonical CBOR, as the Base Profile defines it (BP-34 to BP-40).
 *
 * The functions that read take a byte source and start at its first byte, or at a position in it. They return 0, or
 * cl_error(CL_ERR_MALFORMED) or cl_error(CL_ERR_UNSUPPORTED), and then their outputs have no meaning.
 */
#ifndef CL_CBOR_H
#define CL_CBOR_H

#include "byte_source.h"

/* The major types, as they are encoded. */
typedef enum {
	CL_CBOR_UNSIGNED = 0,
	CL_CBOR_NEGATIVE = 1,
	CL_CBOR_BYTES = 2,
	CL_CBOR_TEXT = 3,
	CL_CBOR_ARRAY = 4,
	CL_CBOR_MAP = 5,
	CL_CBOR_TAG = 6,
	CL_CBOR_SIMPLE = 7
} cl_cbor_major;

typedef struct {
	cl_cbor_major major;
	/* The number, the length of a string, the number of items or pairs, the tag, or the simple value (BP-35). */
	uint64_t argument;
	/* How many bytes the head has. */
	uint32_t size;
} cl_cbor_head;

/* The longest head that cl_cbor_write_head writes. */
#define CL_CBOR_MAX_HEAD 5U

/** Reads the head at position, and checks that it's complete and in its shortest form (BP-36). */
int cl_cbor_read_head(cl_byte_source *source, uint32_t position, cl_cbor_head *head);

/**
 * Finds the size of the item at the start, with everything in it (BP-38). It checks each head, but not the order of map
 * keys and not UTF-8. The nesting has no limit.
 */
int cl_cbor_skip(cl_byte_source *source, uint32_t *size);

/**
 * Checks that the item at the start is well-formed and canonical, at any depth, and finds its size (BP-37). Nesting of
 * more than 16 levels is CL_ERR_UNSUPPORTED.
 */
int cl_cbor_validate(cl_byte_source *source, uint32_t *size);

/** Whether value is one of the simple values that the profile allows: false, true, null and undefined. */
bool cl_cbor_is_simple_value(uint32_t value);

/** Writes the shortest head for major and argument (BP-39), and returns its size. */
uint32_t cl_cbor_write_head(cl_cbor_major major, uint32_t argument, uint8_t head[CL_CBOR_MAX_HEAD]);

#endif
