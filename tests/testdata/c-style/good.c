/* Code that follows vm/c-style.md: tests/c_style.py must find nothing in it. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHUNK_SIZE 32U
#define TRY(call)                                                                                                      \
	do {                                                                                                           \
		cl_status status_ = (call);                                                                            \
		if (status_ != CL_OK) {                                                                                \
			return status_;                                                                                \
		}                                                                                                      \
	} while (0)

typedef uint16_t cl_status;
enum {
	CL_OK = 0,
	CL_FATAL = 0x01FF
};

/* What a store needs to know about its flash. */
typedef struct {
	uint32_t sector_size;
	uint32_t sector_count;
	cl_status (*read)(void *ctx, uint32_t address, uint8_t *dst, size_t len);
	void *ctx;
} sample_flash;

static const uint8_t ERASED[CHUNK_SIZE] = {0xFF, 0xFF};

static size_t min_size(size_t first, size_t second)
{
	return first < second ? first : second;
}

static bool is_erased_chunk(const uint8_t *chunk, size_t length)
{
	for (size_t i = 0; i < length; i++) {
		if (chunk[i] != ERASED[0]) {
			return false;
		}
	}
	return true;
}

/* Compares a range of the flash with erased bytes, a chunk at a time, to keep the stack small. */
cl_status sample_is_erased(const sample_flash *flash, uint32_t address, size_t length, bool *erased)
{
	uint8_t chunk[CHUNK_SIZE];

	*erased = false;

	for (size_t offset = 0; offset < length; offset += CHUNK_SIZE) {
		size_t chunk_length = min_size(length - offset, CHUNK_SIZE);

		TRY(flash->read(flash->ctx, address + (uint32_t)offset, chunk, chunk_length));

		if (!is_erased_chunk(chunk, chunk_length)) {
			return CL_OK;
		}
	}

	*erased = true;
	return CL_OK;
}

/* Adds three bytes of the flash. clang-tidy counts a local in each TRY too, which the guideline for locals doesn't. */
cl_status sample_sum(const sample_flash *flash, uint32_t address, uint32_t *sum)
{
	uint32_t first_address = address;
	uint32_t second_address = first_address + 1;
	uint32_t third_address = second_address + 1;
	uint8_t first = 0;
	uint8_t second = 0;
	uint8_t third = 0;

	TRY(flash->read(flash->ctx, first_address, &first, 1));
	TRY(flash->read(flash->ctx, second_address, &second, 1));
	TRY(flash->read(flash->ctx, third_address, &third, 1));

	uint32_t partial = (uint32_t)first + second;
	uint32_t total = partial + third;
	*sum = total;
	return CL_OK;
}

/* NOLINTNEXTLINE(readability-identifier-length): the standard calls it q. */
bool sample_is_valid(const sample_flash *flash, uint32_t q)
{
	bool has_sectors = flash != NULL && flash->sector_count != 0;

	return has_sectors && q != 0;
}
