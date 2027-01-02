/*
 * tfm_commands.c - the shell's `tfm` commands: the services of TF-M that the vault stands on, used directly.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/shell/shell.h>

#include "psa/client.h"
#include "psa/crypto.h"
#include "psa_manifest/sid.h"
#include "shell_vault.h"

#define P256_BITS      256U
#define SIGNATURE_SIZE 64U
#define KEY_SIZE       32U

#define MAX_RANDOM     64U
#define DEFAULT_RANDOM 16U

#define MAJOR_VERSION_SHIFT 8U
#define MINOR_VERSION_MASK  0xFFU

static int show_version(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint32_t framework = psa_framework_version();

	(void)argument_count;
	(void)arguments;
	shell_print(shell, "TF-M              %s", CL_SHELL_TFM_VERSION);
	shell_print(shell, "PSA framework     %u.%u", (unsigned int)(framework >> MAJOR_VERSION_SHIFT),
		    (unsigned int)(framework & MINOR_VERSION_MASK));
	shell_print(shell, "CARDLANG service  %u", (unsigned int)psa_version(CARDLANG_SERVICE_SID));
	return 0;
}

static int show_random(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint8_t bytes[MAX_RANDOM];
	uint32_t length = DEFAULT_RANDOM;
	psa_status_t status;

	if (argument_count > 1U && !cl_shell_read_number(shell, arguments[1], &length)) {
		return -EINVAL;
	}
	if (length == 0U || length > sizeof bytes) {
		shell_error(shell, "Ask for 1 to %u bytes.", MAX_RANDOM);
		return -EINVAL;
	}
	status = psa_generate_random(bytes, length);
	if (status != PSA_SUCCESS) {
		shell_error(shell, "TF-M's status is %d.", (int)status);
		return -EIO;
	}
	cl_shell_print_hex(shell, "", bytes, length);
	return 0;
}

/* Uses a key that may sign and not leave, then asks for its private half. */
static psa_status_t use_key(const struct shell *shell, psa_key_id_t key, psa_status_t *exported)
{
	static const uint8_t message[] = "a message";
	uint8_t signature[SIGNATURE_SIZE];
	uint8_t private_key[KEY_SIZE];
	size_t length = 0;
	psa_status_t status = psa_sign_message(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), message, sizeof message - 1U,
					       signature, sizeof signature, &length);

	if (status == PSA_SUCCESS) {
		cl_shell_print_hex(shell, "It signs:  ", signature, length);
		*exported = psa_export_key(key, private_key, sizeof private_key, &length);
	}
	return status;
}

static int try_key(const struct shell *shell, size_t argument_count, char **arguments)
{
	psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_id_t key;
	psa_status_t exported = PSA_SUCCESS;
	psa_status_t status;

	(void)argument_count;
	(void)arguments;
	psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&attributes, P256_BITS);
	psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_MESSAGE);
	psa_set_key_algorithm(&attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
	status = psa_generate_key(&attributes, &key);
	if (status == PSA_SUCCESS) {
		shell_print(shell, "TF-M made a P-256 key pair whose private key may only be used to sign.");
		status = use_key(shell, key, &exported);
		/* It was for this one command. If this fails, the key stays until the next start. */
		(void)psa_destroy_key(key);
	}
	if (status != PSA_SUCCESS) {
		shell_error(shell, "TF-M's status is %d.", (int)status);
		return -EIO;
	}
	if (exported != PSA_ERROR_NOT_PERMITTED) {
		shell_error(shell, "TF-M should have refused to export it, but its status is %d.", (int)exported);
		return -EIO;
	}
	shell_print(shell, "TF-M refuses to export it, with status %d (not permitted), so the private key stays there.",
		    (int)exported);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(TFM_COMMANDS,
			       SHELL_CMD_ARG(version, NULL, "The versions of TF-M and of the vault's service",
					     show_version, 1, 0),
			       SHELL_CMD_ARG(random, NULL, "[count]: random bytes from TF-M", show_random, 1, 1),
			       SHELL_CMD_ARG(key, NULL, "Make a key that signs, but can't be exported", try_key, 1, 0),
			       SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(tfm, &TFM_COMMANDS, "Trusted Firmware-M (TF-M), used directly, without the vault", NULL);
