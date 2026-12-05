/*
 * cbor.c - canonical CBOR (cbor.h). It follows the reference, src/cardlang/platform/testcbor.py, and
 * tests/cbor_check.py compares the two. The reference is recursive. Here, the containers that are open are on a stack
 * of fixed size.
 */
#include "cbor.h"

#include <limits.h>

#include "native_result.h"
#include "utf8.h"

#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		int result_ = (call);                                                                                  \
		if (result_ != 0) {                                                                                    \
			return result_;                                                                                \
		}                                                                                                      \
	} while (0)

/* How many levels validate must support, the outermost item included (BP-37). */
#define MAX_DEPTH 16U

/* A head's first byte: the major type in the upper 3 bits, and the additional information in the lower 5. */
#define MAJOR_SHIFT     5U
#define ADDITIONAL_MASK 0x1FU

/*
 * The additional information is the argument itself, if it's below ADDITIONAL_1_BYTE. Otherwise it says how many bytes
 * of the argument follow. With the major type SIMPLE, 2, 4 and 8 bytes are floating-point numbers.
 */
enum {
	ADDITIONAL_1_BYTE = 24,
	ADDITIONAL_2_BYTES = 25,
	ADDITIONAL_4_BYTES = 26,
	ADDITIONAL_8_BYTES = 27
};

enum {
	SIMPLE_FALSE = 20,
	SIMPLE_UNDEFINED = 23
};

static bool is_string(const cl_cbor_head *head)
{
	return head->major == CL_CBOR_BYTES || head->major == CL_CBOR_TEXT;
}

/* ADDITIONAL_1_BYTE to ADDITIONAL_8_BYTES as the number of bytes. */
static uint32_t argument_length(uint32_t additional)
{
	return 1U << (additional - ADDITIONAL_1_BYTE);
}

/* The smallest argument that needs length bytes: it doesn't fit into half as many, or into the first byte. */
static uint64_t smallest_argument(uint32_t length)
{
	uint32_t half = length >> 1;

	return length == 1 ? ADDITIONAL_1_BYTE : 1ULL << (half * CHAR_BIT);
}

bool cl_cbor_is_simple_value(uint32_t value)
{
	return value >= SIMPLE_FALSE && value <= SIMPLE_UNDEFINED;
}

/* The argument of a head of the major type SIMPLE. */
static int check_simple(uint32_t additional)
{
	if (cl_cbor_is_simple_value(additional)) {
		return 0;
	}

	bool is_float = additional >= ADDITIONAL_2_BYTES && additional <= ADDITIONAL_8_BYTES;

	return cl_error(is_float ? CL_ERR_UNSUPPORTED : CL_ERR_MALFORMED);
}

/* Reads the argument of length bytes at position, the most significant byte first. */
static int read_argument(cl_byte_source *source, uint32_t position, uint32_t length, uint64_t *argument)
{
	if (length > source->length - position) {
		return cl_error(CL_ERR_MALFORMED);
	}

	*argument = 0;
	for (uint32_t i = 0; i < length; i++) {
		*argument = (*argument << CHAR_BIT) | cl_source_byte(source, position + i);
	}
	return *argument < smallest_argument(length) ? cl_error(CL_ERR_MALFORMED) : 0;
}

int cl_cbor_read_head(cl_byte_source *source, uint32_t position, cl_cbor_head *head)
{
	if (position >= source->length) {
		return cl_error(CL_ERR_MALFORMED);
	}

	uint8_t initial = cl_source_byte(source, position);
	uint32_t additional = initial & ADDITIONAL_MASK;

	head->major = (cl_cbor_major)(initial >> MAJOR_SHIFT);
	head->argument = additional;
	head->size = 1;

	if (head->major == CL_CBOR_SIMPLE) {
		return check_simple(additional);
	}
	if (additional < ADDITIONAL_1_BYTE) {
		return 0;
	}
	if (additional > ADDITIONAL_8_BYTES) {
		/* Reserved values, and indefinite lengths. */
		return cl_error(CL_ERR_MALFORMED);
	}

	head->size = 1 + argument_length(additional);
	return read_argument(source, position + 1, argument_length(additional), &head->argument);
}

/* Moves position past a string's content, if the content is complete. */
static int skip_content(const cl_byte_source *source, const cl_cbor_head *head, uint32_t *position)
{
	if (head->argument > source->length - *position) {
		return cl_error(CL_ERR_MALFORMED);
	}
	*position += (uint32_t)head->argument;
	return 0;
}

#define ITEMS_PER_PAIR 2U

/* How many items are directly inside the one with this head, but at most limit. */
static uint64_t items_inside(const cl_cbor_head *head, uint64_t limit)
{
	uint64_t count = 0;

	switch (head->major) {
	case CL_CBOR_ARRAY:
		count = head->argument;
		break;
	case CL_CBOR_MAP:
		/* An argument over the limit could overflow. */
		count = head->argument > limit ? limit : ITEMS_PER_PAIR * head->argument;
		break;
	case CL_CBOR_TAG:
		count = 1;
		break;
	default:
		break;
	}
	return count > limit ? limit : count;
}

int cl_cbor_skip(cl_byte_source *source, uint32_t *size)
{
	/*
	 * The items still to read, but at most limit. Each takes at least one byte, so a count over the length fails in
	 * the same way as any larger one, and it can't overflow.
	 */
	uint64_t limit = (uint64_t)source->length + 1;
	uint64_t pending = 1;
	uint32_t position = 0;

	while (pending > 0) {
		cl_cbor_head head;

		TRY(cl_cbor_read_head(source, position, &head));
		position += head.size;
		pending--;

		if (is_string(&head)) {
			TRY(skip_content(source, &head, &position));
		}

		pending += items_inside(&head, limit);
		if (pending > limit) {
			pending = limit;
		}
	}

	*size = position;
	return 0;
}

/* Bytes of the source, from start up to end, which isn't included. */
typedef struct {
	uint32_t start;
	uint32_t end;
} byte_range;

/*
 * An array, a map or a tag whose items aren't all read yet. A tag is an array of one item. It's kept to 16 bytes,
 * because MAX_DEPTH of them are on the C stack.
 */
typedef struct {
	/* The items still to read, or the pairs of a map. It's at most the source's length + 1, and a view is below
	 * 2^29. */
	unsigned int remaining: 30;
	unsigned int is_map: 1;
	/* Of a map: the next item is a value, and not a key. */
	unsigned int expects_value: 1;
	/* Of a map: where the current key starts, and the key before it. The range is empty before the first key. */
	uint32_t key_start;
	byte_range previous_key;
} container;

typedef struct {
	cl_byte_source *source;
	uint32_t position;
	uint32_t depth;
	container open[MAX_DEPTH];
} validation;

static bool expects_key(const container *current)
{
	return current->is_map && !current->expects_value;
}

/* Whether the first range comes before the second in bytewise order. */
static bool is_before(cl_byte_source *source, byte_range first, byte_range second)
{
	while (first.start < first.end && second.start < second.end) {
		uint8_t first_byte = cl_source_byte(source, first.start);
		uint8_t second_byte = cl_source_byte(source, second.start);

		if (first_byte != second_byte) {
			return first_byte < second_byte;
		}
		first.start++;
		second.start++;
	}
	return first.start == first.end && second.start < second.end;
}

static void open_container(validation *state, const cl_cbor_head *head)
{
	uint32_t limit = state->source->length + 1;
	uint64_t count = head->major == CL_CBOR_TAG ? 1 : head->argument;
	container *opened = &state->open[state->depth];

	opened->remaining = count > limit ? limit : (uint32_t)count;
	opened->is_map = head->major == CL_CBOR_MAP;
	opened->expects_value = 0;
	opened->previous_key = (byte_range){0, 0};
	state->depth++;
}

/* Whether the head is that of an array, a map or a tag with something in it. */
static bool has_items(const cl_cbor_head *head)
{
	if (head->major == CL_CBOR_ARRAY || head->major == CL_CBOR_MAP) {
		return head->argument > 0;
	}
	return head->major == CL_CBOR_TAG;
}

/* Reads a string's content. Text must be valid UTF-8. */
static int read_string(validation *state, const cl_cbor_head *head)
{
	uint32_t start = state->position;

	TRY(skip_content(state->source, head, &state->position));

	if (head->major == CL_CBOR_TEXT && !cl_utf8_is_valid(state->source, start, (uint32_t)head->argument)) {
		return cl_error(CL_ERR_MALFORMED);
	}
	return 0;
}

/* Reads the next item. If it has items inside, only its head is read, and it's the innermost open container then. */
static int read_item(validation *state, bool *is_complete)
{
	cl_cbor_head head;

	if (state->depth == MAX_DEPTH) {
		return cl_error(CL_ERR_UNSUPPORTED);
	}
	if (state->depth > 0) {
		/* Only used if the item is a key. */
		state->open[state->depth - 1].key_start = state->position;
	}

	TRY(cl_cbor_read_head(state->source, state->position, &head));
	state->position += head.size;

	*is_complete = !has_items(&head);
	if (!*is_complete) {
		open_container(state, &head);
	}
	return is_string(&head) ? read_string(state, &head) : 0;
}

/* A map's key ends at the position: the keys must strictly increase (BP-36). */
static int finish_key(validation *state, container *map)
{
	byte_range key = {map->key_start, state->position};
	bool is_first = map->previous_key.end == 0;

	if (!is_first && !is_before(state->source, map->previous_key, key)) {
		return cl_error(CL_ERR_MALFORMED);
	}
	map->previous_key = key;
	map->expects_value = 1;
	return 0;
}

/* An item ends at the position. It may be the last one of its container, which then ends here too, and so on. */
static int finish_item(validation *state)
{
	while (state->depth > 0) {
		container *current = &state->open[state->depth - 1];

		if (expects_key(current)) {
			return finish_key(state, current);
		}

		current->expects_value = 0;
		current->remaining--;
		if (current->remaining > 0) {
			return 0;
		}
		state->depth--;
	}
	return 0;
}

int cl_cbor_validate(cl_byte_source *source, uint32_t *size)
{
	/* About 270 bytes, over what CS-32 allows a local variable: the VM has no other memory for it. */
	validation state;

	state.source = source;
	state.position = 0;
	state.depth = 0;

	do {
		bool is_complete;

		TRY(read_item(&state, &is_complete));
		if (is_complete) {
			TRY(finish_item(&state));
		}
	} while (state.depth > 0);

	*size = state.position;
	return 0;
}

/* The additional information for an argument that doesn't fit into the first byte. */
static uint32_t additional_for(uint32_t argument)
{
	if (argument <= UINT8_MAX) {
		return ADDITIONAL_1_BYTE;
	}
	return argument <= UINT16_MAX ? ADDITIONAL_2_BYTES : ADDITIONAL_4_BYTES;
}

uint32_t cl_cbor_write_head(cl_cbor_major major, uint32_t argument, uint8_t head[CL_CBOR_MAX_HEAD])
{
	uint32_t initial = (uint32_t)major << MAJOR_SHIFT;

	if (argument < ADDITIONAL_1_BYTE) {
		head[0] = (uint8_t)(initial | argument);
		return 1;
	}

	uint32_t additional = additional_for(argument);
	uint32_t length = argument_length(additional);

	head[0] = (uint8_t)(initial | additional);
	for (uint32_t i = length; i > 0; i--) {
		head[i] = (uint8_t)argument;
		argument >>= CHAR_BIT;
	}
	return 1 + length;
}
