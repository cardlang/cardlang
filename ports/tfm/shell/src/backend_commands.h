/*
 * backend_commands.h - the shell's `backend` commands, and the last one sent, which an attacker could have recorded.
 */
#ifndef CARDLANG_BACKEND_COMMANDS_H
#define CARDLANG_BACKEND_COMMANDS_H

#include "backend.h"
#include "vault_client.h"

/** The last command that the backend sent since the start, or NULL. */
const cl_backend_message *cl_backend_last_message(void);

/** Gives the vault a command as it came from the network. The digest is of the payload, from the vault. */
cl_vault_status cl_backend_deliver(cl_vault *vault, const cl_backend_message *message,
				   uint8_t digest[CL_VAULT_DIGEST_SIZE]);

#endif
