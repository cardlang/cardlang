/*
 * attack_commands.c - the shell's `attack` commands. Each does what malicious firmware in the normal world could do,
 * and says whether the secure side refused it.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include "backend_commands.h"
#include "cardlang_tfm.h"
#include "psa/client.h"
#include "psa/crypto.h"
#include "psa_manifest/sid.h"
#include "shell_vault.h"
#include "vault_client.h"
#include "vault_commands.h"

/* The numbers of the vault's keys in TF-M's crypto service, as ports/tfm/hal/hal_tfm.h gives them out: a range for each
 * applet. */
#define VAULT_KEY_BASE    0x00C1A000U
#define KEYS_OF_AN_APPLET 16U
/* Of each key, `attack export_key` asks for an export and for a signature. */
#define CALLS_FOR_KEYS    (2U * KEYS_OF_AN_APPLET)
#define KEY_SIZE          32U
#define SIGNATURE_SIZE    64U

/* How much `attack pointer` asks for. */
#define STOLEN_SIZE 16U
#define ECHO_SIZE   64U

/* Time for the terminal to show a line, before a read that may restart the device. */
#define SHOW_LINE_MS 50

/* Arguments, after the command's name. */
#define SECOND_ARGUMENT 2U
#define ONE_ARGUMENT    2
#define TWO_ARGUMENTS   3

/* A word in the normal world, for comparison. */
#define ORDINARY_VALUE 0x600DF00DU
static volatile uint32_t ordinary_word = ORDINARY_VALUE;

/* Says how an attack on the vault ended. It must end with one of the vault's errors. */
static int judge(const struct shell *shell, const cl_vault *vault, cl_vault_status status)
{
	if (status == CL_VAULT_OK) {
		shell_error(shell, "THE ATTACK WORKED. It should have been refused.");
		return -EIO;
	}
	if (status != CL_VAULT_REFUSED) {
		return cl_shell_report(shell, status);
	}
	shell_print(shell, "The vault refused: %s.", cl_vault_error_name(vault->error_code));
	cl_shell_explain_refusal(shell, vault->error_code);
	return 0;
}

static int read_memory(const struct shell *shell, size_t argument_count, char **arguments)
{
	const char *target = arguments[1];
	const char *owner = "";
	uint32_t address;
	uint32_t value;

	(void)argument_count;
	if (strcmp(target, "secure") == 0) {
		address = CONFIG_CARDLANG_SECURE_ADDRESS;
		owner = ", in the secure world's memory";
	} else if (strcmp(target, "ordinary") == 0) {
		address = (uint32_t)(uintptr_t)&ordinary_word;
		owner = ", in the shell's own memory";
	} else if (!cl_shell_read_number(shell, target, &address)) {
		return -EINVAL;
	}
	address &= ~(uint32_t)(sizeof value - 1U);

	shell_print(shell, "Reading address 0x%08x%s.", (unsigned int)address, owner);
	shell_print(shell, "If the hardware blocks the read, the device restarts.");
	/* Only a wake-up ends a sleep early, and nothing wakes this thread. */
	(void)k_msleep(SHOW_LINE_MS);
	value = *(const volatile uint32_t *)(uintptr_t)address;
	shell_print(shell, "It has 0x%08x, so the normal world may read this address.", (unsigned int)value);
	return 0;
}

/* Asks the partition to echo bytes from one address to another. */
static psa_status_t echo(const void *source, void *destination)
{
	psa_invec input = {source, STOLEN_SIZE};
	psa_outvec output = {destination, ECHO_SIZE};

	return psa_call(CARDLANG_SERVICE_HANDLE, CARDLANG_TFM_PING, &input, 1, &output, 1);
}

static int pass_pointers(const struct shell *shell, size_t argument_count, char **arguments)
{
	void *secure = (void *)(uintptr_t)CONFIG_CARDLANG_SECURE_ADDRESS;
	uint8_t source[STOLEN_SIZE] = {0};
	uint8_t destination[ECHO_SIZE];
	psa_status_t control = echo(source, destination);
	psa_status_t reading = echo(secure, destination);
	psa_status_t writing = echo(source, secure);

	(void)argument_count;
	(void)arguments;
	shell_print(shell,
		    "A call to the secure world says where its request is, and where the answer should go. The secure");
	shell_print(shell,
		    "world reads and writes there itself, so an attacker can try to pass an address in secure memory.");
	shell_print(shell, "This call copies the request to the answer, with the two of them:");
	shell_print(shell, "  both in the shell's memory:                           status %d", (int)control);
	shell_print(shell, "  the request in secure memory, to get a copy of it:    status %d", (int)reading);
	shell_print(shell, "  the answer in secure memory, to overwrite it:         status %d", (int)writing);
	if (reading == PSA_SUCCESS || writing == PSA_SUCCESS || control != PSA_SUCCESS) {
		shell_error(shell, "THE ATTACK WORKED, or the first call failed. Only the last two should be refused.");
		return -EIO;
	}
	shell_print(shell,
		    "Status 0 is a success. TF-M refused the other two, because the shell may not use those addresses");
	shell_print(shell, "itself.");
	return 0;
}

static int flip_bit(const struct shell *shell, size_t argument_count, char **arguments)
{
	static cl_named_blob changed;
	const cl_named_blob *blob;
	uint32_t index;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL || !cl_shell_read_number(shell, arguments[SECOND_ARGUMENT], &index)) {
		return -EINVAL;
	}
	blob = cl_shell_find_blob(shell, arguments[1]);
	if (blob == NULL) {
		return -ENOENT;
	}
	if (index >= blob->length) {
		shell_error(shell, "%s has bytes 0 to %u.", blob->name, (unsigned int)blob->length - 1U);
		return -EINVAL;
	}

	changed = *blob;
	changed.data[index] ^= 1U;
	shell_print(shell, "The attacker changes one bit in a copy of %s: byte %u was %02x, and is now %02x.",
		    blob->name, (unsigned int)index, blob->data[index], changed.data[index]);
	return judge(shell, vault, cl_shell_unseal(shell, vault, changed.data, changed.length));
}

static int roll_back(const struct shell *shell, size_t argument_count, char **arguments)
{
	const cl_named_blob *blob;
	uint32_t counter;
	uint32_t value;
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL) {
		return -ENODEV;
	}
	blob = cl_shell_find_blob(shell, arguments[1]);
	if (blob == NULL) {
		return -ENOENT;
	}
	counter = blob->data[CL_VAULT_BLOB_COUNTER];
	status = cl_vault_increment_counter(vault, counter, &value);
	if (status != CL_VAULT_OK) {
		return cl_shell_report(shell, status);
	}
	shell_print(shell, "The blob %s was sealed when counter %u was at %u, and it has that value in it.", blob->name,
		    (unsigned int)counter, (unsigned int)cl_shell_blob_counter_value(blob));
	shell_print(shell, "The firmware raises the counter to %u, as it would before it seals something newer.",
		    (unsigned int)value);
	shell_print(shell, "The attacker puts the old blob back, and the vault is asked to unseal it.");
	return judge(shell, vault, cl_shell_unseal(shell, vault, blob->data, blob->length));
}

static int replay(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint8_t digest[CL_VAULT_DIGEST_SIZE];
	const cl_backend_message *message = cl_backend_last_message();
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	(void)arguments;
	if (vault == NULL) {
		return -ENODEV;
	}
	if (message == NULL) {
		shell_error(shell, "There is no command to replay. Send one first: backend send hello");
		return -ENOENT;
	}
	shell_print(shell, "The attacker has recorded command %u and sends it again. Its signature is still genuine.",
		    (unsigned int)message->sequence);
	return judge(shell, vault, cl_backend_deliver(vault, message, digest));
}

static int export_keys(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint8_t bytes[SIGNATURE_SIZE];
	uint8_t digest[CL_VAULT_DIGEST_SIZE] = {0};
	size_t length;
	uint32_t first;
	uint32_t refused = 0;
	psa_status_t status = PSA_SUCCESS;
	const cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	(void)arguments;
	if (vault == NULL) {
		return -ENODEV;
	}
	first = VAULT_KEY_BASE + vault->applet * KEYS_OF_AN_APPLET;
	for (psa_key_id_t key = first; key < first + KEYS_OF_AN_APPLET; key++) {
		status = psa_export_key(key, bytes, KEY_SIZE, &length);
		refused += status != PSA_SUCCESS ? 1U : 0U;
		status = psa_sign_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), digest, sizeof digest, bytes, sizeof bytes,
				       &length);
		refused += status != PSA_SUCCESS ? 1U : 0U;
	}
	shell_print(shell, "TF-M's crypto service keeps the vault's keys, under numbers from 0x%08x to 0x%08x.",
		    (unsigned int)first, (unsigned int)(first + KEYS_OF_AN_APPLET - 1U));
	shell_print(shell, "The normal world asked it to export each of them, and to sign with each.");
	if (refused != CALLS_FOR_KEYS) {
		shell_error(shell, "THE ATTACK WORKED for %u of these calls.",
			    (unsigned int)(CALLS_FOR_KEYS - refused));
		return -EIO;
	}
	shell_print(shell,
		    "TF-M refused all %u calls, the last with status %d, because only the caller that made a key can "
		    "use it.",
		    (unsigned int)refused, (int)status);
	return 0;
}

/* The calls that would start a new session for the vault. All of them should be refused. */
static void ask_for_new_session(const struct shell *shell, uint32_t applet)
{
	static const struct {
		const char *name;
		int32_t type;
	} calls[] = {
		{"install      ", CARDLANG_TFM_INSTALL},
		{"end session  ", CARDLANG_TFM_SESSION_END},
		{"start session", CARDLANG_TFM_SESSION_START},
		{"deselect     ", CARDLANG_TFM_DESELECT},
	};
	uint8_t answer[ECHO_SIZE];

	for (size_t i = 0; i < ARRAY_SIZE(calls); i++) {
		psa_invec input = {&applet, sizeof applet};
		psa_outvec output = {answer, sizeof answer};
		psa_status_t called = psa_call(CARDLANG_SERVICE_HANDLE, calls[i].type, &input, 1, &output, 1);

		shell_print(shell, "%s: status %d", calls[i].name, (int)called);
	}
	/* The security reset has no answer, and leaves this applet alone. */
	(void)psa_call(CARDLANG_SERVICE_HANDLE, CARDLANG_TFM_RESET, NULL, 0, NULL, 0);
}

/* Tries to restart the vault's session, which would set its PCRs to zero. */
static int restart_session(const struct shell *shell, size_t argument_count, char **arguments)
{
	static const uint8_t empty[CL_VAULT_DIGEST_SIZE];
	uint8_t before[CL_VAULT_DIGEST_SIZE];
	uint8_t after[CL_VAULT_DIGEST_SIZE];
	cl_vault_status status;
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	(void)arguments;
	if (vault == NULL) {
		return -ENODEV;
	}
	status = cl_vault_read_pcr(vault, 0, before);
	if (status != CL_VAULT_OK) {
		return cl_shell_report(shell, status);
	}
	shell_print(shell, "The PCRs record what the device has booted, and a new session of the vault clears them.");
	shell_print(shell, "An attacker who starts one could then record a good boot instead of the real one.");
	if (memcmp(before, empty, sizeof before) == 0) {
		shell_print(shell, "PCR 0 is still empty, so there is nothing to clear. To record something first:");
		shell_print(shell, "vault pcr extend 0 \"my application\"");
	}
	cl_shell_print_hex(shell, "PCR 0 before: ", before, sizeof before);
	ask_for_new_session(shell, vault->applet);
	status = cl_vault_read_pcr(vault, 0, after);
	if (status != CL_VAULT_OK) {
		return cl_shell_report(shell, status);
	}
	cl_shell_print_hex(shell, "PCR 0 after:  ", after, sizeof after);
	if (memcmp(before, after, sizeof before) != 0) {
		shell_error(shell, "THE ATTACK WORKED. The PCR should have stayed.");
		return -EIO;
	}
	shell_print(shell, "Only the secure world may start this session, so the record of the boot stays.");
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	ATTACK_COMMANDS,
	SHELL_CMD_ARG(read, NULL, "<secure | ordinary | address>: read memory directly", read_memory, ONE_ARGUMENT, 0),
	SHELL_CMD_ARG(pointer, NULL, "Give the secure world an address in its own memory, to read or overwrite it",
		      pass_pointers, 1, 0),
	SHELL_CMD_ARG(flip, NULL, "<blob> <byte>: change one bit of a sealed blob", flip_bit, TWO_ARGUMENTS, 0),
	SHELL_CMD_ARG(rollback, NULL, "<blob>: open an old blob again after an update", roll_back, ONE_ARGUMENT, 0),
	SHELL_CMD_ARG(replay, NULL, "Send the server's last command again", replay, 1, 0),
	SHELL_CMD_ARG(export_key, NULL, "Ask TF-M to export the vault's keys", export_keys, 1, 0),
	SHELL_CMD_ARG(session, NULL, "Restart the vault's session, to clear the PCRs", restart_session, 1, 0),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(attack, &ATTACK_COMMANDS, "What malicious firmware in the normal world could try", NULL);
