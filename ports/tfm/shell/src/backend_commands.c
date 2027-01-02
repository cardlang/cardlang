/*
 * backend_commands.c - the shell's `backend` commands, which play the server (backend.h).
 */
#include "backend_commands.h"

#include <errno.h>
#include <string.h>

#include <zephyr/shell/shell.h>

#include "shell_vault.h"

static cl_backend_message last_message;
static bool has_message;

const cl_backend_message *cl_backend_last_message(void)
{
	return has_message ? &last_message : NULL;
}

cl_vault_status cl_backend_deliver(cl_vault *vault, const cl_backend_message *message,
				   uint8_t digest[CL_VAULT_DIGEST_SIZE])
{
	cl_vault_command command = {message->payload, message->payload_length, message->sequence, message->signature,
				    message->signature_length};

	return cl_vault_verify_command(vault, &command, digest);
}

static int send_text(const struct shell *shell, size_t argument_count, char **arguments)
{
	const char *text = arguments[1];
	uint8_t device[CL_VAULT_POINT_SIZE];
	uint8_t digest[CL_VAULT_DIGEST_SIZE];
	cl_vault *vault = cl_shell_vault(shell);
	cl_vault_status status;
	psa_status_t signing;

	(void)argument_count;
	if (vault == NULL) {
		return -ENODEV;
	}
	status = cl_vault_get_public_key(vault, device);
	if (status != CL_VAULT_OK) {
		return cl_shell_report(shell, status);
	}

	has_message = false;
	signing = cl_backend_sign(device, (const uint8_t *)text, strlen(text), &last_message);
	if (signing != PSA_SUCCESS) {
		shell_error(shell, "The server couldn't sign: TF-M's status is %d.", (int)signing);
		return -EIO;
	}
	has_message = true;
	shell_print(shell, "The server signed command %u: %s", (unsigned int)last_message.sequence, text);

	status = cl_backend_deliver(vault, &last_message, digest);
	if (status == CL_VAULT_OK) {
		shell_print(shell,
			    "The vault accepted it: the server signed it for this device, and its number is new.");
		shell_print(shell, "The firmware of a real product would now carry it out. This demo only checks it.");
	}
	return cl_shell_report(shell, status);
}

SHELL_STATIC_SUBCMD_SET_CREATE(BACKEND_COMMANDS,
			       SHELL_CMD_ARG(send, NULL,
					     "<text>: sign a command for this device, and give it to the vault",
					     send_text, 2, 0),
			       SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(backend, &BACKEND_COMMANDS,
		   "Plays the server that signs commands for the device. The demo's private key is a published "
		   "one. In a product, only the server has it.",
		   NULL);
