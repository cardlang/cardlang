/*
 * main.c - the shell's application. Zephyr runs the shell in a thread of its own.
 */
#include "vault_commands.h"

int main(void)
{
	cl_vault_commands_start();
	return 0;
}
