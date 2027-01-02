/*
 * vault_commands.c - the shell's `vault` commands, on the client of vault_client.h.
 */
#include "vault_commands.h"

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include "backend.h"
#include "shell_vault.h"

/* The commands' arguments, after their name. */
enum {
	FIRST_ARGUMENT = 1,
	SECOND_ARGUMENT = 2,
	THIRD_ARGUMENT = 3,
	FOURTH_ARGUMENT = 4
};

/* How many arguments a command has, its name included. */
enum {
	NO_ARGUMENTS = 1,
	ONE_ARGUMENT = 2,
	TWO_ARGUMENTS = 3
};

/* Room for a text of this length in quotes, even if every character in it is a quote, which takes four. */
#define QUOTED_SIZE(length) (4U * (length) + sizeof "''")

/* The arguments of a printf that writes an attestation's message: the format, then the nonce in quotes. */
#define ATTESTATION_SIZE (64U + QUOTED_SIZE(CL_VAULT_MAX_NONCE))

/* How long `counter run` waits after each step, before it looks for the Enter key. Waiting for the key itself could
 * answer it within a few milliseconds of the last line, which a board's USB bridge may not bear (call_pause.c). */
#define RUN_PAUSE_MS 10

#define BYTE_MASK    0xFFU
#define BYTE_3_SHIFT 24U
#define BYTE_2_SHIFT 16U
#define BYTE_1_SHIFT 8U

/* A SubjectPublicKeyInfo of a P-256 key, up to its point (RFC 5480). */
static const uint8_t KEY_HEAD[] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01,
				   0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00};

static int show_info(const struct shell *shell, size_t argument_count, char **arguments)
{
	cl_vault_info info;
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	(void)arguments;
	if (vault == NULL) {
		return -ENODEV;
	}
	status = cl_vault_get_info(vault, &info);
	if (status != CL_VAULT_OK) {
		return cl_shell_report(shell, status);
	}

	shell_print(shell, "version     %s", info.version);
	shell_print(shell, "phase       %s", info.is_locked ? "locked, in use" : "provisioning");
	shell_print(shell, "signatures  %u", (unsigned int)info.signature_count);
	shell_print(shell, "counters    %u", (unsigned int)info.counter_count);
	shell_print(shell, "PCRs        %u", (unsigned int)info.pcr_count);
	return 0;
}

static int show_public_key(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint8_t key[sizeof KEY_HEAD + CL_VAULT_POINT_SIZE];
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	(void)arguments;
	if (vault == NULL) {
		return -ENODEV;
	}
	memcpy(key, KEY_HEAD, sizeof KEY_HEAD);
	status = cl_vault_get_public_key(vault, &key[sizeof KEY_HEAD]);
	if (status == CL_VAULT_OK) {
		cl_shell_print_pem(shell, "PUBLIC KEY", key, sizeof key);
	}
	return cl_shell_report(shell, status);
}

static int make_csr(const struct shell *shell, size_t argument_count, char **arguments)
{
	cl_vault_bytes csr;
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL) {
		return -ENODEV;
	}
	status = cl_vault_make_csr(vault, arguments[FIRST_ARGUMENT], &csr);
	if (status == CL_VAULT_OK) {
		cl_shell_print_pem(shell, "CERTIFICATE REQUEST", csr.data, csr.length);
		shell_print(shell, "\nTo check it on a PC, save it as csr.pem, then:\n");
		shell_print(shell, "openssl req -in csr.pem -noout -verify -subject");
	}
	return cl_shell_report(shell, status);
}

static int set_backend_key(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint8_t point[CL_VAULT_POINT_SIZE];
	psa_status_t exported;
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	(void)arguments;
	if (vault == NULL) {
		return -ENODEV;
	}
	exported = cl_backend_get_public_key(point);
	if (exported != PSA_SUCCESS) {
		shell_error(shell, "The server has no key: TF-M's status is %d.", (int)exported);
		return -EIO;
	}
	status = cl_vault_set_backend_key(vault, point);
	if (status == CL_VAULT_OK) {
		shell_print(shell,
			    "The vault now has the server's public key, to check its commands with. Next: vault lock.");
	}
	return cl_shell_report(shell, status);
}

static int lock_vault(const struct shell *shell, size_t argument_count, char **arguments)
{
	static const char yes[] = "yes";
	uint8_t answer[CL_SHELL_LINE_SIZE];
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	(void)arguments;
	if (vault == NULL) {
		return -ENODEV;
	}

	shell_print(shell,
		    "This ends the provisioning for good. The vault can then be used, but the server's key can't");
	shell_print(shell, "be changed any more.");
	shell_fprintf(shell, SHELL_NORMAL, "Type yes to lock the vault: ");
	if (shell_readline(shell, answer, sizeof answer, K_FOREVER) < 0 || strcmp((const char *)answer, yes) != 0) {
		shell_print(shell, "The vault isn't locked.");
		return 0;
	}

	status = cl_vault_lock(vault);
	if (status == CL_VAULT_OK) {
		shell_print(shell, "The vault is locked. It now signs, seals data and checks the server's commands.");
	}
	return cl_shell_report(shell, status);
}

static int sign_text(const struct shell *shell, size_t argument_count, char **arguments)
{
	static char quoted[QUOTED_SIZE(CL_SHELL_LINE_SIZE)];
	static char message[sizeof "%s " + sizeof quoted];
	const char *text = arguments[FIRST_ARGUMENT];
	uint8_t digest[CL_VAULT_DIGEST_SIZE];
	size_t digest_length;
	cl_vault_bytes signature;
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL) {
		return -ENODEV;
	}
	if (!cl_shell_quote(text, quoted, sizeof quoted) ||
	    psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)text, strlen(text), digest, sizeof digest,
			     &digest_length) != PSA_SUCCESS) {
		shell_error(shell, "The shell couldn't hash the text.");
		return -EIO;
	}

	status = cl_vault_sign(vault, digest, &signature);
	if (status == CL_VAULT_OK) {
		(void)snprintk(message, sizeof message, "%%s %s", quoted);
		cl_shell_print_signature(shell, &signature, message);
	}
	return cl_shell_report(shell, status);
}

static int attest(const struct shell *shell, size_t argument_count, char **arguments)
{
	/* What the printf writes: the label, the nonce, and the count's four bytes, in octal. */
	static char quoted[QUOTED_SIZE(CL_VAULT_MAX_NONCE)];
	static char message[ATTESTATION_SIZE];
	const char *nonce = arguments[FIRST_ARGUMENT];
	size_t nonce_length = strlen(nonce);
	uint32_t count;
	cl_vault_bytes signature;
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL) {
		return -ENODEV;
	}
	if (nonce_length < CL_VAULT_MIN_NONCE || nonce_length > CL_VAULT_MAX_NONCE) {
		shell_error(shell, "A nonce has %u to %u characters, and this one %u.", CL_VAULT_MIN_NONCE,
			    CL_VAULT_MAX_NONCE, (unsigned int)nonce_length);
		return -EINVAL;
	}

	status = cl_vault_attest(vault, (const uint8_t *)nonce, nonce_length, &signature, &count);
	if (status == CL_VAULT_OK && cl_shell_quote(nonce, quoted, sizeof quoted)) {
		(void)snprintk(message, sizeof message, "'%s%%s\\%03o\\%03o\\%03o\\%03o' %s", CL_VAULT_ATTEST_LABEL,
			       (unsigned int)(count >> BYTE_3_SHIFT), (unsigned int)(count >> BYTE_2_SHIFT & BYTE_MASK),
			       (unsigned int)(count >> BYTE_1_SHIFT & BYTE_MASK), (unsigned int)(count & BYTE_MASK),
			       quoted);
		shell_print(shell, "It signs the nonce and the number of signatures so far, %u.", (unsigned int)count);
		cl_shell_print_signature(shell, &signature, message);
	}
	return cl_shell_report(shell, status);
}

/* Reads a list of PCRs such as 0,2 as a selection, in which bit k selects PCR k. */
static bool read_pcr_list(const struct shell *shell, const char *list, uint32_t *selection)
{
	*selection = 0;
	for (const char *next = list; *next != '\0'; next++) {
		if (*next == ',') {
			continue;
		}
		if (*next < '0' || *next > '3') {
			shell_error(shell, "%s isn't a list of PCRs, such as 0 or 0,2. There are PCRs 0 to 3.", list);
			return false;
		}
		*selection |= 1U << (uint32_t)(*next - '0');
	}
	return true;
}

static int seal_text(const struct shell *shell, size_t argument_count, char **arguments)
{
	const char *text = arguments[SECOND_ARGUMENT];
	uint32_t counter = 0;
	uint32_t pcrs = 0;
	cl_vault_bytes sealed;
	cl_named_blob *blob;
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	if (vault == NULL) {
		return -ENODEV;
	}
	if (argument_count > THIRD_ARGUMENT && !cl_shell_read_number(shell, arguments[THIRD_ARGUMENT], &counter)) {
		return -EINVAL;
	}
	if (argument_count > FOURTH_ARGUMENT && !read_pcr_list(shell, arguments[FOURTH_ARGUMENT], &pcrs)) {
		return -EINVAL;
	}
	blob = cl_shell_place_for_blob(shell, arguments[FIRST_ARGUMENT]);
	if (blob == NULL) {
		return -ENOMEM;
	}

	status = cl_vault_seal(vault, (const uint8_t *)text, strlen(text), counter, pcrs, &sealed);
	if (status == CL_VAULT_OK && sealed.length > sizeof blob->data) {
		status = CL_VAULT_BAD_ANSWER;
	}
	if (status != CL_VAULT_OK) {
		return cl_shell_report(shell, status);
	}
	/* The name fits: cl_shell_place_for_blob() has checked it. */
	memcpy(blob->name, arguments[FIRST_ARGUMENT], strlen(arguments[FIRST_ARGUMENT]) + 1U);
	memcpy(blob->data, sealed.data, sealed.length);
	blob->length = sealed.length;

	cl_shell_print_hex(shell, "", blob->data, blob->length);
	shell_print(shell, "That's the wrapped text, called a blob. Only this vault can open it.");
	shell_print(shell, "It has the value of counter %u in it, which is %u now. The shell keeps it as %s.",
		    (unsigned int)counter, (unsigned int)cl_shell_blob_counter_value(blob), blob->name);
	return 0;
}

cl_vault_status cl_shell_unseal(const struct shell *shell, cl_vault *vault, const uint8_t *blob, size_t length)
{
	cl_vault_bytes text;
	cl_vault_status status = cl_vault_unseal(vault, blob, length, &text);

	if (status == CL_VAULT_OK) {
		shell_print(shell, "%.*s", (int)text.length, (const char *)text.data);
	}
	return status;
}

/* The argument is a blob in hex if it's too long for a name. */
static int unseal_blob(const struct shell *shell, size_t argument_count, char **arguments)
{
	static uint8_t bytes[CL_SHELL_LINE_SIZE];
	const char *argument = arguments[FIRST_ARGUMENT];
	const cl_named_blob *blob;
	size_t length;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL) {
		return -ENODEV;
	}
	if (strlen(argument) < CL_BLOB_NAME_SIZE) {
		blob = cl_shell_find_blob(shell, argument);
		return blob == NULL ? -ENOENT
				    : cl_shell_report(shell, cl_shell_unseal(shell, vault, blob->data, blob->length));
	}

	length = hex2bin(argument, strlen(argument), bytes, sizeof bytes);
	if (length == 0U) {
		shell_error(shell, "That's neither a blob's name nor a blob in hex.");
		return -EINVAL;
	}
	return cl_shell_report(shell, cl_shell_unseal(shell, vault, bytes, length));
}

static int print_counter(const struct shell *shell, cl_vault_status status, uint32_t counter, uint32_t value)
{
	if (status == CL_VAULT_OK) {
		shell_print(shell, "counter %u is at %u", (unsigned int)counter, (unsigned int)value);
	}
	return cl_shell_report(shell, status);
}

static int read_counter(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint32_t counter;
	uint32_t value = 0;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL || !cl_shell_read_number(shell, arguments[FIRST_ARGUMENT], &counter)) {
		return -EINVAL;
	}
	return print_counter(shell, cl_vault_read_counter(vault, counter, &value), counter, value);
}

static int increment_counter(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint32_t counter;
	uint32_t value = 0;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL || !cl_shell_read_number(shell, arguments[FIRST_ARGUMENT], &counter)) {
		return -EINVAL;
	}
	return print_counter(shell, cl_vault_increment_counter(vault, counter, &value), counter, value);
}

static int raise_counter(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint32_t counter;
	uint32_t value;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL || !cl_shell_read_number(shell, arguments[FIRST_ARGUMENT], &counter) ||
	    !cl_shell_read_number(shell, arguments[SECOND_ARGUMENT], &value)) {
		return -EINVAL;
	}
	return print_counter(shell, cl_vault_raise_counter(vault, counter, value), counter, value);
}

static int run_counter(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint8_t line[CL_SHELL_LINE_SIZE];
	uint32_t counter;
	uint32_t value = 0;
	int result = 0;
	int key = -ETIMEDOUT;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL || !cl_shell_read_number(shell, arguments[FIRST_ARGUMENT], &counter)) {
		return -EINVAL;
	}
	shell_print(shell,
		    "The counter goes up until you press Enter. On a board, you can pull the cable at any moment.");
	while (result == 0 && key == -ETIMEDOUT) {
		result = print_counter(shell, cl_vault_increment_counter(vault, counter, &value), counter, value);
		/* Only a wake-up ends a sleep early, and nothing wakes this thread. */
		(void)k_msleep(RUN_PAUSE_MS);
		key = shell_readline(shell, line, sizeof line, K_NO_WAIT);
	}
	return result;
}

static int print_pcr(const struct shell *shell, cl_vault_status status, const uint8_t value[CL_VAULT_DIGEST_SIZE])
{
	if (status == CL_VAULT_OK) {
		cl_shell_print_hex(shell, "", value, CL_VAULT_DIGEST_SIZE);
	}
	return cl_shell_report(shell, status);
}

static int read_pcr(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint32_t pcr;
	uint8_t value[CL_VAULT_DIGEST_SIZE];
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL || !cl_shell_read_number(shell, arguments[FIRST_ARGUMENT], &pcr)) {
		return -EINVAL;
	}
	return print_pcr(shell, cl_vault_read_pcr(vault, pcr, value), value);
}

/* Measures a text, which stands for the next boot stage, and extends the PCR with the measurement. */
static int extend_pcr(const struct shell *shell, size_t argument_count, char **arguments)
{
	const char *text = arguments[SECOND_ARGUMENT];
	uint32_t pcr;
	size_t length;
	uint8_t measurement[CL_VAULT_DIGEST_SIZE];
	uint8_t value[CL_VAULT_DIGEST_SIZE];
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL || !cl_shell_read_number(shell, arguments[FIRST_ARGUMENT], &pcr)) {
		return -EINVAL;
	}
	if (psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)text, strlen(text), measurement, sizeof measurement,
			     &length) != PSA_SUCCESS) {
		shell_error(shell, "The shell couldn't hash the text.");
		return -EIO;
	}
	status = cl_vault_extend_pcr(vault, pcr, measurement, value);
	if (status == CL_VAULT_OK) {
		shell_print(shell,
			    "PCR %u now has the SHA-256 of its old value and the text's SHA-256:", (unsigned int)pcr);
	}
	return print_pcr(shell, status, value);
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	COUNTER_COMMANDS, SHELL_CMD_ARG(read, NULL, "<counter 0-7>: show its value", read_counter, ONE_ARGUMENT, 0),
	SHELL_CMD_ARG(inc, NULL, "<counter>: add 1", increment_counter, ONE_ARGUMENT, 0),
	SHELL_CMD_ARG(raise, NULL, "<counter> <value>: go up to a value", raise_counter, TWO_ARGUMENTS, 0),
	SHELL_CMD_ARG(run, NULL, "<counter>: add 1 until Enter is pressed, or the power is cut", run_counter,
		      ONE_ARGUMENT, 0),
	SHELL_SUBCMD_SET_END);

SHELL_STATIC_SUBCMD_SET_CREATE(PCR_COMMANDS,
			       SHELL_CMD_ARG(read, NULL, "<PCR 0-3>: show its value", read_pcr, ONE_ARGUMENT, 0),
			       SHELL_CMD_ARG(extend, NULL, "<PCR> <text>: record the text's SHA-256", extend_pcr,
					     TWO_ARGUMENTS, 0),
			       SHELL_SUBCMD_SET_END);

SHELL_STATIC_SUBCMD_SET_CREATE(
	VAULT_COMMANDS, SHELL_CMD_ARG(info, NULL, "The vault's phase, and how much it has", show_info, NO_ARGUMENTS, 0),
	SHELL_CMD_ARG(pubkey, NULL, "The device's public key", show_public_key, NO_ARGUMENTS, 0),
	SHELL_CMD_ARG(csr, NULL, "<name>: a certificate signing request, before the lock", make_csr, ONE_ARGUMENT, 0),
	SHELL_CMD_ARG(backend_key, NULL, "Give the vault the server's public key, before the lock", set_backend_key,
		      NO_ARGUMENTS, 0),
	SHELL_CMD_ARG(lock, NULL, "End the provisioning for good, and start using the vault", lock_vault, NO_ARGUMENTS,
		      0),
	SHELL_CMD_ARG(sign, NULL, "<text>: sign its SHA-256 with the device's key", sign_text, ONE_ARGUMENT, 0),
	SHELL_CMD_ARG(attest, NULL, "<nonce>: sign a server's nonce of 16 to 64 characters", attest, ONE_ARGUMENT, 0),
	SHELL_CMD_ARG(seal, NULL,
		      "<name> <text> [counter] [PCRs, such as 0,2]: wrap a text so that only this vault can open it",
		      seal_text, TWO_ARGUMENTS, 2),
	SHELL_CMD_ARG(unseal, NULL, "<name, or a blob in hex>: unwrap a sealed text", unseal_blob, ONE_ARGUMENT, 0),
	SHELL_CMD_ARG(counter, &COUNTER_COMMANDS, "Counters that only go up", NULL, NO_ARGUMENTS, 0),
	SHELL_CMD_ARG(pcr, &PCR_COMMANDS, "Registers that record what booted", NULL, NO_ARGUMENTS, 0),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(vault, &VAULT_COMMANDS, "The device vault, an applet in the secure world", NULL);
