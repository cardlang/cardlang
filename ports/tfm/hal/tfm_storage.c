/*
 * tfm_storage.c - the TF-M HAL's storage (HAL-15 to HAL-20): the application's data partition in the journal, with
 * atomic updates and transactions. Persistent key changes join the transaction, since the key map is in the journal
 * too (HAL-19, BP-24, JNL-26).
 */
#include <string.h>

#include "tfm_internal.h"

uint32_t cl_hal_storage_size(cl_hal *hal)
{
	return hal->partition_size;
}

uint32_t cl_hal_atomic_capacity(cl_hal *hal)
{
	return cl_journal_atomic_capacity(&hal->store->journal);
}

cl_status cl_hal_read(cl_hal *hal, uint32_t offset, uint8_t *destination, uint32_t length)
{
	TRY(cl_tfm_recover(hal));
	if (offset > hal->partition_size || length > hal->partition_size - offset) {
		return CL_FATAL;
	}
	return cl_tfm_journal_status(hal->store, cl_journal_read(&hal->store->journal, cl_tfm_data_partition(hal),
								 offset, destination, length));
}

cl_status cl_hal_update_begin(cl_hal *hal, uint32_t offset, uint32_t length)
{
	TRY(cl_tfm_recover(hal));
	if (hal->update.is_open || offset > hal->partition_size || length > hal->partition_size - offset) {
		return CL_FATAL;
	}
	if (length > cl_hal_atomic_capacity(hal)) {
		return CL_TXN_CAPACITY;
	}
	TRY(cl_tfm_journal_status(
		hal->store, cl_journal_update_begin(&hal->store->journal, cl_tfm_data_partition(hal), offset, length)));
	hal->update.is_open = true;
	hal->update.offset = offset;
	hal->update.length = length;
	return CL_OK;
}

cl_status cl_hal_update_write(cl_hal *hal, uint32_t offset, const uint8_t *source, uint32_t length)
{
	if (!hal->update.is_open || offset < hal->update.offset ||
	    length > hal->update.length - (offset - hal->update.offset)) {
		return CL_FATAL;
	}
	return cl_tfm_journal_status(hal->store, cl_journal_update_write(&hal->store->journal, offset, source, length));
}

cl_status cl_hal_update_end(cl_hal *hal)
{
	if (!hal->update.is_open) {
		return CL_FATAL;
	}
	hal->update.is_open = false;
	return cl_tfm_journal_status(hal->store, cl_journal_update_end(&hal->store->journal));
}

cl_status cl_hal_update_abort(cl_hal *hal)
{
	if (hal->update.is_open && !hal->store->is_down) {
		/* An abort can't fail in a way the caller could act on. */
		(void)cl_journal_update_abort(&hal->store->journal);
	}
	hal->update.is_open = false;
	return CL_OK;
}

/* One chunk of a copy: read from the data, and written into the open update. */
static cl_status copy_chunk(cl_hal *hal, uint32_t destination_offset, uint32_t source_offset, uint32_t length)
{
	cl_tfm_store *store = hal->store;
	TRY(cl_tfm_journal_status(store, cl_journal_read(&store->journal, cl_tfm_data_partition(hal), source_offset,
							 hal->work->chunk, length)));
	return cl_tfm_journal_status(
		store, cl_journal_update_write(&store->journal, destination_offset, hal->work->chunk, length));
}

/*
 * The source is read in chunks while the update is open: an open update is invisible to reads (HAL-20), so the
 * chunks are the whole source as it was (HAL-18).
 */
cl_status cl_hal_copy(cl_hal *hal, uint32_t destination_offset, uint32_t source_offset, uint32_t length)
{
	TRY(cl_tfm_recover(hal));
	if (source_offset > hal->partition_size || length > hal->partition_size - source_offset) {
		return CL_FATAL;
	}
	TRY(cl_hal_update_begin(hal, destination_offset, length));
	for (uint32_t done = 0; done < length;) {
		uint32_t chunk_length = cl_tfm_minimum(length - done, CL_TFM_CHUNK);
		cl_status status = copy_chunk(hal, destination_offset + done, source_offset + done, chunk_length);
		if (status != CL_OK) {
			(void)cl_hal_update_abort(hal);
			return status;
		}
		done += chunk_length;
	}
	return cl_hal_update_end(hal);
}

cl_status cl_hal_txn_begin(cl_hal *hal)
{
	if (hal->in_transaction) {
		return CL_FATAL;
	}
	TRY(cl_tfm_recover(hal));
	TRY(cl_tfm_journal_status(hal->store, cl_journal_txn_begin(&hal->store->journal)));
	hal->in_transaction = true;
	return CL_OK;
}

cl_status cl_hal_txn_abort(cl_hal *hal)
{
	bool was_in_transaction = hal->in_transaction;
	hal->in_transaction = false;
	if (!was_in_transaction || hal->store->is_down) {
		return CL_OK;
	}
	/* The key map rolls back with the data. */
	TRY(cl_tfm_journal_status(hal->store, cl_journal_txn_abort(&hal->store->journal)));
	return cl_tfm_load_key_map(hal);
}

cl_status cl_hal_txn_commit(cl_hal *hal)
{
	if (!hal->in_transaction) {
		return CL_FATAL;
	}
	hal->in_transaction = false;
	cl_status status = cl_tfm_journal_status(hal->store, cl_journal_txn_commit(&hal->store->journal));
	if (status == CL_COMMIT_FAILED) {
		/* Rolled back. */
		TRY(cl_tfm_load_key_map(hal));
	}
	if (status != CL_OK) {
		return status;
	}
	/* The key map as it is now is committed. */
	memset(hal->committed_slots, 0, sizeof hal->committed_slots);
	for (uint32_t i = 0; i < CL_TFM_PERSISTENT_KEYS; i++) {
		if (hal->persistent_keys[i].used) {
			hal->committed_slots[hal->persistent_keys[i].backend_slot] = true;
			hal->persistent_keys[i].is_new = false;
		}
	}
	cl_tfm_sweep(hal);
	return CL_OK;
}
