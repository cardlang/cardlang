/*
 * vault_commands.c - the shell's `vault` commands, on the client of vault_client.h.
 */
#include "vault_commands.h"

#include <errno.h>
#include <stddef.h>

#include <zephyr/shell/shell.h>
#include <zephyr/sys/printk.h>

#include "vault_client.h"

static cl_vault vault;
static cl_vault_status open_status = CL_VAULT_UNAVAILABLE;

static const char *describe(cl_vault_status status)
{
	switch (status) {
	case CL_VAULT_OK:
		return "done";
	case CL_VAULT_UNAVAILABLE:
		return "this firmware has no vault that can run on the stored data";
	case CL_VAULT_NOT_CALLED:
		return "TF-M refused the call";
	case CL_VAULT_REFUSED:
		return "the vault refused";
	case CL_VAULT_BAD_ANSWER:
	default:
		return "the vault gave no valid answer";
	}
}

void cl_vault_commands_start(void)
{
	open_status = cl_vault_open(&vault);
	if (open_status != CL_VAULT_OK) {
		printk("The vault can't be used: %s.\n", describe(open_status));
	}
}

/* Prints why a command failed, and gives the shell its return value. */
static int report(const struct shell *shell, cl_vault_status status)
{
	if (status == CL_VAULT_OK) {
		return 0;
	}
	if (status == CL_VAULT_REFUSED) {
		shell_error(shell, "The vault refused, with its error %u.", vault.error_code);
	} else if (status == CL_VAULT_NOT_CALLED) {
		shell_error(shell, "TF-M refused the call, with status %d.", (int)vault.service_status);
	} else {
		shell_error(shell, "Failed: %s.", describe(status));
	}
	return -EIO;
}

static int show_info(const struct shell *shell, size_t argument_count, char **arguments)
{
	cl_vault_info info;
	cl_vault_status status = open_status;

	(void)argument_count;
	(void)arguments;
	if (status == CL_VAULT_OK) {
		status = cl_vault_get_info(&vault, &info);
	}
	if (status != CL_VAULT_OK) {
		return report(shell, status);
	}

	shell_print(shell, "version     %s", info.version);
	shell_print(shell, "phase       %s", info.is_locked ? "locked, in use" : "provisioning");
	shell_print(shell, "signatures  %u", (unsigned int)info.signature_count);
	shell_print(shell, "counters    %u", (unsigned int)info.counter_count);
	shell_print(shell, "PCRs        %u", (unsigned int)info.pcr_count);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(VAULT_COMMANDS, SHELL_CMD_ARG(info, NULL, "The vault's state", show_info, 1, 0),
			       SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(vault, &VAULT_COMMANDS, "The device vault, on the secure side", NULL);
