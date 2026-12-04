/*
 * utf8.h - whether bytes are UTF-8 text.
 */
#ifndef CL_UTF8_H
#define CL_UTF8_H

#include "byte_source.h"

/**
 * Whether the length bytes from start are well-formed UTF-8, as RFC 3629 defines it: shortest forms only, no
 * surrogates, and nothing above U+10FFFF. The bytes must lie within the source.
 */
bool cl_utf8_is_valid(cl_byte_source *source, uint32_t start, uint32_t length);

#endif
