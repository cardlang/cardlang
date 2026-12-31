/*
 * vault_cbor.h - the maps in the device vault's messages, in CBOR (RFC 8949). The keys of each map are the numbers from
 * 1 on, in order, so the writer and the reader count them.
 */
#ifndef CARDLANG_VAULT_CBOR_H
#define CARDLANG_VAULT_CBOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vault_client.h"

/** A map being written into a buffer. */
typedef struct {
	uint8_t *next;
	/** How much of the buffer is left. */
	size_t room;
	/** The key of the last entry. */
	uint32_t key;
	/** Something didn't fit, and the map is useless. */
	bool is_full;
} cl_cbor_writer;

/** What is left to read of a map. */
typedef struct {
	const uint8_t *next;
	size_t length;
	/** The key of the last entry. */
	uint32_t key;
} cl_cbor_reader;

/** Writes the head of a map. The entries follow, in the order of their keys. */
void cl_cbor_write_map(cl_cbor_writer *writer, uint32_t entry_count);

/** Writes the next entry: a number. */
void cl_cbor_write_number(cl_cbor_writer *writer, uint32_t value);

/** Writes the next entry: a byte string. */
void cl_cbor_write_bytes(cl_cbor_writer *writer, const uint8_t *data, size_t length);

/** Writes the next entry: a text, which ends with a 0 that isn't written. */
void cl_cbor_write_text(cl_cbor_writer *writer, const char *text);

/** Reads the head of a map with this many entries. This and what follows give CL_VAULT_BAD_ANSWER for anything else. */
cl_vault_status cl_cbor_read_map(cl_cbor_reader *reader, uint32_t entry_count);

/** Reads the next entry: a number. */
cl_vault_status cl_cbor_read_number(cl_cbor_reader *reader, uint32_t *value);

/** Reads the next entry: true or false. */
cl_vault_status cl_cbor_read_bool(cl_cbor_reader *reader, bool *value);

/** Reads the next entry: a byte string, which stays where it is. */
cl_vault_status cl_cbor_read_bytes(cl_cbor_reader *reader, cl_vault_bytes *data);

/** Reads the next entry: a text, copied with a 0 at its end. It's a bad answer if it doesn't fit. */
cl_vault_status cl_cbor_read_text(cl_cbor_reader *reader, char *text, size_t size);

/** Checks that nothing is left. */
cl_vault_status cl_cbor_read_end(const cl_cbor_reader *reader);

#endif
