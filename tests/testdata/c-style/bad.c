/* Code that breaks vm/c-style.md: tests/c_style.py must find the rule that each function and type is named after. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint16_t cl_status;
cl_status sample_call(uint8_t *dst);
void sample_use(uint32_t value);

#define LEAVE_IF(condition)                                                                                            \
	do {                                                                                                           \
		if (condition) {                                                                                       \
			return;                                                                                        \
		}                                                                                                      \
	} while (0)
#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		if ((call) != 0) {                                                                                     \
			return;                                                                                        \
		}                                                                                                      \
	} while (0)

typedef struct {
	uint32_t first, cs09_member;
	uint32_t n;
} cs15_member;

typedef cs15_member *cs24_pointer;

/* --------------------------------------------------------------- CS-39, a banner */

void cs02_long(void)
{
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
	sample_use(0);
}

void cs03_nested(uint32_t count)
{
	for (uint32_t i = 0; i < count; i++) {
		if (i != 0) {
			while (count != i) {
				count--;
			}
		}
	}
}

uint32_t cs04_else(bool ready)
{
	if (ready) {
		return 1;
	} else {
		sample_use(0);
	}
	return 0;
}

uint32_t cs07_choice(bool first, bool second)
{
	return first ? 0 : second ? 1 : 0;
}

void cs09_declaration(void)
{
	uint32_t first = 0, second = 1;

	sample_use(first + second);
}

void cs10_assignment(uint32_t value)
{
	uint32_t copy;

	if ((copy = value) != 0) {
		sample_use(copy);
	}
}

void cs14_Camel(uint32_t someValue)
{
	sample_use(someValue);
}

void cs15_letter(uint32_t x)
{
	uint32_t y = x;

	sample_use(y);
}

void cs19_number(void)
{
	sample_use(77);
}

void cs23_try(uint8_t *dst)
{
	if (dst != NULL) {
		sample_use(0);
	} else
		TRY(sample_call(dst));
	LEAVE_IF(dst == NULL);
	sample_use(0), TRY(sample_call(dst));
}

void cs29_result(uint8_t *dst)
{
	sample_call(dst);
}

void cs31_switch(uint32_t value)
{
	switch (value) {
	case 1:
		sample_use(1);
		break;
	}
}

uint32_t cs32_recursion(uint32_t value)
{
	return value == 0 ? 0 : cs32_recursion(value - 1);
}

void cs32_array(uint32_t length)
{
	uint8_t buffer[length];

	(void)sample_call(buffer);
}

// CS-39, a C99 comment
void cs39_trailing(void)
{
	sample_use(0); /* a comment beside the code */
}

/* NOLINTNEXTLINE(readability-identifier-length) */
void cs40_no_reason(uint32_t q)
{
	sample_use(q);
}
