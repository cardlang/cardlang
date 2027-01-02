/*
 * main.c - the shell's application: it says what this is, and connects the commands to the vault. Zephyr runs the
 * shell in a thread of its own.
 */
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include "shell_vault.h"

int main(void)
{
	printk("\nThis device has two worlds, which its hardware keeps apart. You're in the normal world, in a shell\n"
	       "on Zephyr. The secure world runs TF-M, and in it the device vault, an applet written in CardLang.\n\n"
	       "This is a demo: there is no secure boot, and the debug port is open.\n");
	if (IS_ENABLED(CONFIG_QEMU_TARGET)) {
		printk("On QEMU nothing is secret, because TF-M uses its development keys and predictable random "
		       "numbers.\n");
	}
	printk("Start with vault info. The Tab key lists the commands, and help explains them.\n");
	if (cl_shell_open_vault() != CL_VAULT_OK) {
		printk("The vault can't be used, because this firmware has none that can run on the stored data.\n");
	}
	return 0;
}
