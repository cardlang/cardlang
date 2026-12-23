/*
 * host_random.c - the host HAL's randomness (HAL-28), which is the deterministic generator of the test hook:
 * SHA-256(seed || counter), as the Python VM's (HAL-31). And the other test hooks: the power cut at a commit, and the
 * resources of the test-only catalog (V-33).
 */
#include <limits.h>
#include <string.h>

#include "host_internal.h"

#define SHA256_SIZE  32u
/* The generator's counter, big-endian after the seed. */
#define COUNTER_SIZE 8u

cl_status cl_host_generate(cl_hal *hal, uint8_t *destination, uint32_t length)
{
	uint8_t block[CL_HOST_SEED + COUNTER_SIZE];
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
		uint32_t chunk_length = length - done < SHA256_SIZE ? length - done : SHA256_SIZE;
		memcpy(destination + done, hash, chunk_length);
		done += chunk_length;
	}
	memset(hash, 0, sizeof hash);
	return CL_OK;
}

cl_status cl_hal_random(cl_hal *hal, const cl_out *output)
{
	if (output->cap > CL_HOST_SCRATCH) {
		return CL_ERR_CAPACITY;
	}
	TRY(cl_host_generate(hal, hal->result, output->cap));
	return cl_host_write_result(output, hal->result, output->cap, NULL);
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
	hal->cut_at_commit = commit;
	return CL_OK;
}

/* The resource id, or NULL. */
static cl_host_resource *find_resource(cl_hal *hal, uint32_t id)
{
	for (unsigned index = 0; index < CL_HOST_RESOURCES; index++) {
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
	for (unsigned index = 0; index < CL_HOST_RESOURCES; index++) {
		cl_host_resource *resource = &hal->resources[index];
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
	const cl_host_resource *resource = find_resource(hal, id);
	if (resource == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	*kind = resource->kind;
	*value = resource->value;
	return CL_OK;
}

cl_status cl_hal_test_resource_set(cl_hal *hal, uint32_t id, uint32_t value)
{
	cl_host_resource *resource = find_resource(hal, id);
	if (resource == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	resource->value = value;
	return CL_OK;
}

cl_status cl_hal_test_resource_delete(cl_hal *hal, uint32_t id)
{
	cl_host_resource *resource = find_resource(hal, id);
	if (resource == NULL) {
		return CL_ERR_NOT_FOUND;
	}
	memset(resource, 0, sizeof *resource);
	return CL_OK;
}
