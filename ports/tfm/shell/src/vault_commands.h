/*
 * vault_commands.h - what the shell's `vault` commands share with `attack`.
 */
#ifndef CARDLANG_VAULT_COMMANDS_H
#define CARDLANG_VAULT_COMMANDS_H

#include <stddef.h>
#include <stdint.h>

#include <zephyr/shell/shell.h>

#include "vault_client.h"

/** Opens a blob and prints its text, or why the vault refused. */
cl_vault_status cl_shell_unseal(const struct shell *shell, cl_vault *vault, const uint8_t *blob, size_t length);

#endif
