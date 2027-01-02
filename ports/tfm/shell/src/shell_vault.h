/*
 * shell_vault.h - what the shell's commands share: the connection to the vault, the blobs it sealed, and printing.
 */
#ifndef CARDLANG_SHELL_VAULT_H
#define CARDLANG_SHELL_VAULT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/shell/shell.h>

#include "vault_client.h"

/* The longest line that Zephyr's shell takes, and so the longest text in one. */
#define CL_SHELL_LINE_SIZE 256U

/* A blob's name, with the 0 that ends it. */
#define CL_BLOB_NAME_SIZE 16U

/** A sealed blob, which the shell keeps in ordinary RAM. */
typedef struct {
	/** Empty if the place is free. */
	char name[CL_BLOB_NAME_SIZE];
	size_t length;
	uint8_t data[CL_VAULT_BLOB_PCR_OVERHEAD + CL_SHELL_LINE_SIZE];
} cl_named_blob;

/** Connects to the vault. To be called once, at the start. */
cl_vault_status cl_shell_open_vault(void);

/** The connection to the vault, or NULL if it can't be used, which the function then says. */
cl_vault *cl_shell_vault(const struct shell *shell);

/** Says why a call failed. Returns what a command returns to the shell: 0 if the call succeeded. */
int cl_shell_report(const struct shell *shell, cl_vault_status status);

/** Says why the vault refuses with this error, for the errors whose name may not be enough. */
void cl_shell_explain_refusal(const struct shell *shell, uint16_t error_code);

/** The blob of this name, or NULL if there is none, which the function then says. */
cl_named_blob *cl_shell_find_blob(const struct shell *shell, const char *name);

/** The value that the blob's counter had when the blob was sealed. */
uint32_t cl_shell_blob_counter_value(const cl_named_blob *blob);

/** A place for a blob of this name, its old one or a new one. NULL if there is none, and the function says why. */
cl_named_blob *cl_shell_place_for_blob(const struct shell *shell, const char *name);

/** Reads a number from a command's argument, in decimal or, after 0x, in hex. If it isn't one, says so. */
bool cl_shell_read_number(const struct shell *shell, const char *argument, uint32_t *value);

/** Prints bytes as one line of hex, after a label. */
void cl_shell_print_hex(const struct shell *shell, const char *label, const uint8_t *data, size_t length);

/** Prints a part of a PEM file: up to CL_VAULT_MESSAGE_SIZE bytes in base64, between its two marker lines. */
void cl_shell_print_pem(const struct shell *shell, const char *kind, const uint8_t *data, size_t length);

/**
 * Prints a signature, and the commands that check it on a PC.
 *
 * @param shell     where to print.
 * @param signature in DER.
 * @param message   the arguments of a printf command that writes the signed message, for a POSIX shell.
 */
void cl_shell_print_signature(const struct shell *shell, const cl_vault_bytes *signature, const char *message);

/** Writes a text in single quotes, as a POSIX shell reads it. False if it doesn't fit. */
bool cl_shell_quote(const char *text, char *quoted, size_t size);

#endif
