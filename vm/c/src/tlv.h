/*
 * tlv.h - BER-TLV and DER, as the Base Profile defines them (BP-41 to BP-46), following the reference
 * src/cardlang/platform/testtlv.py.
 *
 * The functions that read take a byte source. They return 0, or cl_error(CL_ERR_MALFORMED) or
 * cl_error(CL_ERR_UNSUPPORTED), and then their outputs have no meaning.
 */
#ifndef CL_TLV_H
#define CL_TLV_H

#include "byte_source.h"

typedef struct {
	/* The tag's bytes, as a big-endian number. */
	uint32_t tag;
	/* The content's length in bytes. */
	uint32_t length;
	/* How many bytes the tag and the length have. */
	uint32_t size;
	/* The tag's class: universal, application, context-specific or private. */
	uint8_t tag_class;
	bool constructed;
} cl_tlv_head;

/* The longest DER head that cl_der_write_head writes: four bytes of tag, and five of length. */
#define CL_DER_MAX_HEAD 9U

/* The longest head that cl_der_integer_head writes: the tag, five bytes of length, and a 0x00 byte. */
#define CL_DER_MAX_INTEGER_HEAD 7U

/** Reads the head of the object at [start, end), and checks that the object fits (BP-42). */
int cl_tlv_read_head(cl_byte_source *source, uint32_t start, uint32_t end, cl_tlv_head *head);

/**
 * Checks that the object at the start is well-formed at any depth, and finds its size (BP-44). Nesting of more than 16
 * levels is CL_ERR_UNSUPPORTED.
 */
int cl_tlv_validate(cl_byte_source *source, uint32_t *size);

/**
 * Writes the DER head of tag and length (BP-45), and gives its size. The tag must be a well-formed BER-TLV tag, or the
 * result is CL_ERR_MALFORMED.
 */
int cl_der_write_head(uint32_t tag, uint32_t length, uint8_t head[CL_DER_MAX_HEAD], uint32_t *size);

/**
 * The DER INTEGER of an unsigned big-endian magnitude (BP-45): writes its head, with a 0x00 byte if one is needed, and
 * finds where the content starts in the magnitude, after its leading zeros. It always succeeds.
 */
void cl_der_integer_head(cl_byte_source *magnitude, uint8_t head[CL_DER_MAX_INTEGER_HEAD], uint32_t *head_length,
			 uint32_t *content_start);

#endif
