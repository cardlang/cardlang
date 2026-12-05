/*
 * utf8.c - see utf8.h.
 */
#include "utf8.h"

#include <stddef.h>

#define CONTINUATION_MIN 0x80U
#define CONTINUATION_MAX 0xBFU

/* The characters whose first byte is between first_min and first_max. */
typedef struct {
	uint8_t first_min;
	uint8_t first_max;
	/* How many bytes the character has. */
	uint8_t length;
	/* The range of the second byte. The bytes after it can be any continuation byte. */
	uint8_t second_min;
	uint8_t second_max;
} character_class;

/*
 * The well-formed characters of more than one byte, as the Unicode Standard lists them (table 3-7). The narrower ranges
 * of the second byte exclude what isn't a shortest form (0xE0, 0xF0), the surrogates (0xED) and what is above U+10FFFF
 * (0xF4).
 */
static const character_class CLASSES[] = {
	{.first_min = 0xC2, .first_max = 0xDF, .length = 2, .second_min = 0x80, .second_max = 0xBF},
	{.first_min = 0xE0, .first_max = 0xE0, .length = 3, .second_min = 0xA0, .second_max = 0xBF},
	{.first_min = 0xE1, .first_max = 0xEC, .length = 3, .second_min = 0x80, .second_max = 0xBF},
	{.first_min = 0xED, .first_max = 0xED, .length = 3, .second_min = 0x80, .second_max = 0x9F},
	{.first_min = 0xEE, .first_max = 0xEF, .length = 3, .second_min = 0x80, .second_max = 0xBF},
	{.first_min = 0xF0, .first_max = 0xF0, .length = 4, .second_min = 0x90, .second_max = 0xBF},
	{.first_min = 0xF1, .first_max = 0xF3, .length = 4, .second_min = 0x80, .second_max = 0xBF},
	{.first_min = 0xF4, .first_max = 0xF4, .length = 4, .second_min = 0x80, .second_max = 0x8F},
};

static const character_class *find_class(uint8_t first)
{
	for (size_t i = 0; i < sizeof CLASSES / sizeof CLASSES[0]; i++) {
		if (first >= CLASSES[i].first_min && first <= CLASSES[i].first_max) {
			return &CLASSES[i];
		}
	}
	return NULL;
}

static bool is_between(uint8_t byte, uint8_t min, uint8_t max)
{
	return byte >= min && byte <= max;
}

/* The length of the character at position, of which available bytes are there, or 0 if it isn't well-formed. */
static uint32_t character_length(cl_byte_source *source, uint32_t position, uint32_t available)
{
	uint8_t first = cl_source_byte(source, position);

	if (first < CONTINUATION_MIN) {
		return 1;
	}

	const character_class *character = find_class(first);

	if (character == NULL || character->length > available) {
		return 0;
	}
	if (!is_between(cl_source_byte(source, position + 1), character->second_min, character->second_max)) {
		return 0;
	}
	for (uint32_t i = 1; i < character->length; i++) {
		if (!is_between(cl_source_byte(source, position + i), CONTINUATION_MIN, CONTINUATION_MAX)) {
			return 0;
		}
	}
	return character->length;
}

bool cl_utf8_is_valid(cl_byte_source *source, uint32_t start, uint32_t length)
{
	uint32_t done = 0;

	while (done < length) {
		uint32_t character = character_length(source, start + done, length - done);

		if (character == 0) {
			return false;
		}
		done += character;
	}
	return true;
}
