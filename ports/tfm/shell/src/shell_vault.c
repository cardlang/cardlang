/*
 * shell_vault.c - what the shell's commands share (shell_vault.h).
 */
#include "shell_vault.h"

#include <errno.h>
#include <string.h>

#include <zephyr/sys/base64.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#define BLOB_COUNT 8U

#define DECIMAL_OR_PREFIX 0

/* A line of PEM: 48 bytes make 64 characters of base64. */
#define PEM_LINE_BYTES 48U
#define PEM_LINE_SIZE  65U

/* The longest ECDSA signature in DER, 72 bytes, in base64, with a 0 at its end. */
#define SIGNATURE_TEXT_SIZE 97U

static cl_vault connection;
static cl_vault_status connection_status = CL_VAULT_UNAVAILABLE;
static cl_named_blob blobs[BLOB_COUNT];

cl_vault_status cl_shell_open_vault(void)
{
	connection_status = cl_vault_open(&connection);
	return connection_status;
}

cl_vault *cl_shell_vault(const struct shell *shell)
{
	if (connection_status != CL_VAULT_OK) {
		(void)cl_shell_report(shell, connection_status);
		return NULL;
	}
	return &connection;
}

void cl_shell_explain_refusal(const struct shell *shell, uint16_t error_code)
{
	/* The errors that a command of this shell can lead to. */
	static const char *const reasons[] = {
		[CL_VAULT_ERROR_NOT_PROVISIONED] =
			"It does this only once it's locked. First vault backend_key, if you "
			"haven't done that yet, then vault lock.",
		[CL_VAULT_ERROR_LOCKED] = "This is part of the provisioning, which ended for good with vault lock.",
		[CL_VAULT_ERROR_NO_BACKEND_KEY] = "It needs the server's public key first: vault backend_key.",
		[CL_VAULT_ERROR_BAD_COUNTER] = "It has counters 0 to 7.",
		[CL_VAULT_ERROR_COUNTER_EXHAUSTED] = "The counter is at its highest value.",
		[CL_VAULT_ERROR_NOT_HIGHER] =
			"A counter only goes up, and this one is already at that value or higher.",
		[CL_VAULT_ERROR_BAD_BLOB] = "This vault didn't seal these bytes, or they have changed since.",
		[CL_VAULT_ERROR_ROLLED_BACK] = "The blob has a lower counter value in it than the counter has now.",
		[CL_VAULT_ERROR_BAD_SIGNATURE] = "The server's key didn't make this signature.",
		[CL_VAULT_ERROR_REPLAYED] = "It has already accepted a command with this number or a higher one.",
		[CL_VAULT_ERROR_BAD_PCR] = "It has PCRs 0 to 3.",
		[CL_VAULT_ERROR_PCR_MISMATCH] = "The blob opens only while the PCRs have the values it was sealed to.",
	};

	if (error_code < ARRAY_SIZE(reasons) && reasons[error_code] != NULL) {
		shell_print(shell, "%s", reasons[error_code]);
	}
}

int cl_shell_report(const struct shell *shell, cl_vault_status status)
{
	switch (status) {
	case CL_VAULT_OK:
		return 0;
	case CL_VAULT_UNAVAILABLE:
		shell_error(shell, "This firmware has no vault that can run on the stored data.");
		break;
	case CL_VAULT_TOO_LONG:
		shell_error(shell, "That's too long for a message to the vault.");
		break;
	case CL_VAULT_NOT_CALLED:
		shell_error(shell, "TF-M refused the call, with status %d.", (int)connection.service_status);
		break;
	case CL_VAULT_REFUSED:
		shell_error(shell, "The vault refused: %s.", cl_vault_error_name(connection.error_code));
		cl_shell_explain_refusal(shell, connection.error_code);
		break;
	case CL_VAULT_BAD_ANSWER:
	default:
		shell_error(shell, "The vault gave no valid answer.");
		break;
	}
	return -EIO;
}

/* The place with this name. The empty name finds a free one. */
static cl_named_blob *find_place(const char *name)
{
	for (size_t i = 0; i < BLOB_COUNT; i++) {
		if (strcmp(blobs[i].name, name) == 0) {
			return &blobs[i];
		}
	}
	return NULL;
}

cl_named_blob *cl_shell_find_blob(const struct shell *shell, const char *name)
{
	cl_named_blob *blob = name[0] == '\0' ? NULL : find_place(name);

	if (blob == NULL) {
		shell_error(shell, "There is no blob named %s. Make one: vault seal %s <text>", name, name);
	}
	return blob;
}

uint32_t cl_shell_blob_counter_value(const cl_named_blob *blob)
{
	return sys_get_be32(&blob->data[CL_VAULT_BLOB_COUNTER_VALUE]);
}

cl_named_blob *cl_shell_place_for_blob(const struct shell *shell, const char *name)
{
	cl_named_blob *blob;

	if (name[0] == '\0' || strlen(name) >= CL_BLOB_NAME_SIZE) {
		shell_error(shell, "A blob's name has 1 to %u characters.", CL_BLOB_NAME_SIZE - 1U);
		return NULL;
	}
	blob = find_place(name);
	if (blob == NULL) {
		blob = find_place("");
	}
	if (blob == NULL) {
		shell_error(shell, "The shell has room for %u blobs, and all are in use. Use one of their names again.",
			    BLOB_COUNT);
	}
	return blob;
}

bool cl_shell_read_number(const struct shell *shell, const char *argument, uint32_t *value)
{
	int error = 0;
	unsigned long number = shell_strtoul(argument, DECIMAL_OR_PREFIX, &error);

	if (error != 0 || argument[0] == '-' || number > UINT32_MAX) {
		shell_error(shell, "%s isn't a number from 0 to 4294967295.", argument);
		return false;
	}
	*value = (uint32_t)number;
	return true;
}

void cl_shell_print_hex(const struct shell *shell, const char *label, const uint8_t *data, size_t length)
{
	shell_fprintf(shell, SHELL_NORMAL, "%s", label);
	for (size_t i = 0; i < length; i++) {
		shell_fprintf(shell, SHELL_NORMAL, "%02x", data[i]);
	}
	shell_fprintf(shell, SHELL_NORMAL, "\n");
}

void cl_shell_print_pem(const struct shell *shell, const char *kind, const uint8_t *data, size_t length)
{
	shell_print(shell, "-----BEGIN %s-----", kind);
	for (size_t offset = 0; offset < length; offset += PEM_LINE_BYTES) {
		uint8_t line[PEM_LINE_SIZE];
		size_t line_length = 0;
		size_t line_bytes = length - offset < PEM_LINE_BYTES ? length - offset : PEM_LINE_BYTES;

		/* A line's bytes always fit. */
		(void)base64_encode(line, sizeof line, &line_length, &data[offset], line_bytes);
		shell_print(shell, "%.*s", (int)line_length, line);
	}
	shell_print(shell, "-----END %s-----", kind);
}

void cl_shell_print_signature(const struct shell *shell, const cl_vault_bytes *signature, const char *message)
{
	uint8_t text[SIGNATURE_TEXT_SIZE];
	size_t text_length = 0;

	if (base64_encode(text, sizeof text, &text_length, signature->data, signature->length) != 0) {
		(void)cl_shell_report(shell, CL_VAULT_BAD_ANSWER);
		return;
	}
	shell_print(shell, "signature  %s", text);
	shell_print(shell, "\nTo check it on a PC, save what vault pubkey prints as key.pem, then:\n");
	shell_print(shell, "printf %s > message", message);
	shell_print(shell, "echo %s | base64 -d > signature", text);
	shell_print(shell, "openssl dgst -sha256 -verify key.pem -signature signature message");
}

bool cl_shell_quote(const char *text, char *quoted, size_t size)
{
	/* Ends the quotes, writes a quote, and opens them again. */
	static const char quote[] = "'\\''";
	size_t used = 0;

	if (size < sizeof "''") {
		return false;
	}
	quoted[used] = '\'';
	used++;
	for (const char *next = text; *next != '\0'; next++) {
		const char *piece = *next == '\'' ? quote : next;
		size_t piece_length = *next == '\'' ? sizeof quote - 1U : 1U;

		if (piece_length > size - used - sizeof "'") {
			return false;
		}
		memcpy(&quoted[used], piece, piece_length);
		used += piece_length;
	}
	memcpy(&quoted[used], "'", sizeof "'");
	return true;
}
