/*
 * tfm_random.c - the TF-M HAL's randomness (HAL-28): the platform's generator, or in a test build the deterministic
 * generator of the test hook, SHA-256(seed || counter) as the host HAL's (HAL-31). And the other test hooks: the power
 * cut at a commit, the resources of the test-only catalog (V-33), and the P-256 scalar of a generated key.
 */
#include <limits.h>
#include <string.h>

#include "tfm_internal.h"

cl_status cl_hal_random(cl_hal *hal, const cl_out *output)
{
	if (output->cap > CL_TFM_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
#ifdef CL_TFM_TEST_HOOKS
	TRY(cl_tfm_generate(hal, hal->work->result, output->cap));
#else
	if (psa_generate_random(hal->work->result, output->cap) != PSA_SUCCESS) {
		return CL_FATAL;
	}
#endif
	return cl_tfm_write_result(output, hal->work->result, output->cap, NULL);
}

/* The order of P-256, less one. */
static const uint8_t P256_N_MINUS_1[CL_TFM_SCALAR] = {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
						      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17,
						      0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x50};

/* A 256-bit number in 32-bit words, the lowest first. */
#define MODULUS_WORDS  8u
#define BORROW_BIT     63u
#define BYTES_PER_WORD 4u

/* The big-endian bytes of word index of a 32-byte number, as a little-endian word. */
static uint32_t word_of(const uint8_t *number, uint32_t index)
{
	const uint8_t *word = number + CL_TFM_SCALAR - BYTES_PER_WORD * (index + 1);
	const uint8_t bytes[BYTES_PER_WORD] = {word[CL_TFM_FOURTH], word[CL_TFM_THIRD], word[CL_TFM_SECOND], word[0]};
	return cl_tfm_get_le32(bytes);
}

/* Every word is looked at, whatever the number, as it's a secret. */
bool cl_tfm_is_scalar(const uint8_t number[CL_TFM_SCALAR])
{
	uint32_t any = 0;
	uint32_t borrow = 0;
	for (uint32_t i = 0; i < MODULUS_WORDS; i++) {
		uint32_t word = word_of(number, i);
		uint64_t difference = (uint64_t)word_of(P256_N_MINUS_1, i) - word - borrow;
		borrow = (uint32_t)(difference >> BORROW_BIT);
		any |= word;
	}
	return any != 0 && borrow == 0;
}

#ifdef CL_TFM_TEST_HOOKS
#define SHA256_SIZE  32u
/* The generator's counter, big-endian after the seed. */
#define COUNTER_SIZE 8u

cl_status cl_tfm_generate(cl_hal *hal, uint8_t *destination, uint32_t length)
{
	uint8_t block[CL_TFM_SEED + COUNTER_SIZE];
	uint8_t hash[SHA256_SIZE];
	memcpy(block, hal->seed, hal->seed_length);
	for (uint32_t done = 0; done < length;) {
		uint64_t counter = hal->counter;
		hal->counter++;
		for (uint32_t i = 0; i < COUNTER_SIZE; i++) {
			block[hal->seed_length + i] = (uint8_t)(counter >> (CHAR_BIT * (COUNTER_SIZE - 1 - i)));
		}
		size_t hash_length = 0;
		if (psa_hash_compute(PSA_ALG_SHA_256, block, hal->seed_length + COUNTER_SIZE, hash, sizeof hash,
				     &hash_length) != PSA_SUCCESS) {
			return CL_FATAL;
		}
		uint32_t chunk_length = cl_tfm_minimum(length - done, SHA256_SIZE);
		memcpy(destination + done, hash, chunk_length);
		done += chunk_length;
	}
	memset(hash, 0, sizeof hash);
	return CL_OK;
}

/* A 288-bit number, in words as above: room for twice the modulus. */
#define WORDS       9u
#define SOURCE_BITS (CL_TFM_SCALAR_SOURCE * CHAR_BIT)
#define TOP_BIT     31u

/* number = 2 * number + bit. */
static void shift_in(uint32_t number[WORDS], uint32_t bit)
{
	uint32_t carry = bit;
	for (uint32_t i = 0; i < WORDS; i++) {
		uint32_t top = number[i] >> TOP_BIT;
		number[i] = (number[i] << 1) | carry;
		carry = top;
	}
}

static bool at_least(const uint32_t number[WORDS], const uint32_t modulus[WORDS])
{
	for (uint32_t i = WORDS; i-- > 0;) {
		if (number[i] != modulus[i]) {
			return number[i] > modulus[i];
		}
	}
	return true;
}

static void subtract(uint32_t number[WORDS], const uint32_t modulus[WORDS])
{
	uint32_t borrow = 0;
	for (uint32_t i = 0; i < WORDS; i++) {
		uint64_t difference = (uint64_t)number[i] - modulus[i] - borrow;
		number[i] = (uint32_t)difference;
		borrow = (uint32_t)(difference >> BORROW_BIT);
	}
}

/* The remainder is computed a bit at a time: r = 2r + the next bit of x, then r -= m if r >= m. */
void cl_tfm_reduce_scalar(const uint8_t source[CL_TFM_SCALAR_SOURCE], uint8_t reduced[CL_TFM_SCALAR])
{
	uint32_t remainder[WORDS] = {0};
	uint32_t modulus[WORDS] = {0};
	for (uint32_t i = 0; i < MODULUS_WORDS; i++) {
		modulus[i] = word_of(P256_N_MINUS_1, i);
	}
	for (uint32_t bit = 0; bit < SOURCE_BITS; bit++) {
		shift_in(remainder, (source[bit / CHAR_BIT] >> (CHAR_BIT - 1 - bit % CHAR_BIT)) & 1u);
		if (at_least(remainder, modulus)) {
			subtract(remainder, modulus);
		}
	}
	/* + 1 */
	for (uint32_t i = 0, carry = 1; i < WORDS && carry; i++) {
		remainder[i]++;
		carry = remainder[i] == 0;
	}
	for (uint32_t i = 0; i < MODULUS_WORDS; i++) {
		uint8_t *word = reduced + CL_TFM_SCALAR - BYTES_PER_WORD * (i + 1);
		word[CL_TFM_FOURTH] = (uint8_t)remainder[i];
		word[CL_TFM_THIRD] = (uint8_t)(remainder[i] >> (CL_TFM_SECOND * CHAR_BIT));
		word[CL_TFM_SECOND] = (uint8_t)(remainder[i] >> (CL_TFM_THIRD * CHAR_BIT));
		word[0] = (uint8_t)(remainder[i] >> (CL_TFM_FOURTH * CHAR_BIT));
	}
}

cl_status cl_hal_test_seed(cl_hal *hal, const uint8_t *seed, uint32_t length)
{
	if (length > sizeof hal->seed) {
		return CL_ERR_CAPACITY;
	}
	memcpy(hal->seed, seed, length);
	hal->seed_length = length;
	hal->counter = 0;
	return CL_OK;
}

cl_status cl_hal_test_interrupt_commit(cl_hal *hal, uint32_t commit)
{
	hal->store->cut_at_commit = commit;
	return CL_OK;
}

/* The resource id, or NULL. */
static cl_tfm_resource *find_resource(cl_hal *hal, uint32_t id)
{
	for (unsigned index = 0; index < CL_TFM_RESOURCES; index++) {
		if (hal->resources[index].used && hal->resources[index].id == id) {
			return &hal->resources[index];
		}
	}
	return NULL;
}

cl_status cl_hal_test_resource_create(cl_hal *hal, uint32_t id, uint32_t kind)
{
	if (find_resource(hal, id) != NULL) {
		return CL_ERR_ALREADY_EXISTS;
	}
	for (unsigned index = 0; index < CL_TFM_RESOURCES; index++) {
		cl_tfm_resource *resource = &hal->resources[index];
		if (!resource->used) {
			resource->used = true;
			resource->id = id;
			resource->kind = kind;
			resource->value = 0;
			return CL_OK;
		}
	}
	return CL_ERR_CAPACITY;
}

cl_status cl_hal_test_resource_get(cl_hal *hal, uint32_t id, uint32_t *kind, uint32_t *value)
{
	const cl_tfm_resource *resource = find_resource(hal, id);
	if (resource == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	*kind = resource->kind;
	*value = resource->value;
	return CL_OK;
}

cl_status cl_hal_test_resource_set(cl_hal *hal, uint32_t id, uint32_t value)
{
	cl_tfm_resource *resource = find_resource(hal, id);
	if (resource == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	resource->value = value;
	return CL_OK;
}

cl_status cl_hal_test_resource_delete(cl_hal *hal, uint32_t id)
{
	cl_tfm_resource *resource = find_resource(hal, id);
	if (resource == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	memset(resource, 0, sizeof *resource);
	return CL_OK;
}
#endif
