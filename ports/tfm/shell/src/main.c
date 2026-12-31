/*
 * main.c - the shell's application: it says what this is, and connects the commands to the vault. Zephyr runs the
 * shell in a thread of its own.
 */
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include "shell_vault.h"

int main(void)
{
	printk("\nA shell in the normal world of a TrustZone-M device, with CardLang's device vault on the secure "
	       "side.\n"
	       "This is a demo: there is no secure boot, and the debug port is open.\n");
	if (IS_ENABLED(CONFIG_QEMU_TARGET)) {
		printk("On QEMU nothing is secret: TF-M has its development keys, and a random generator with a fixed "
		       "seed.\n");
	}
	printk("Try: vault info, tfm key, attack read secure. The Tab key lists the commands.\n");
	if (cl_shell_open_vault() != CL_VAULT_OK) {
		printk("The vault can't be used: this firmware has none that can run on the stored data.\n");
	}
	return 0;
}
