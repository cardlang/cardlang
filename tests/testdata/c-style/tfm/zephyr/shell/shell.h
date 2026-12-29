/* A stand-in for Zephyr's header: what ports/tfm/shell/ uses of it. */
#ifndef STAND_IN_ZEPHYR_SHELL_H
#define STAND_IN_ZEPHYR_SHELL_H

#include <stddef.h>

struct shell;

typedef int (*shell_handler)(const struct shell *shell, size_t argument_count, char **arguments);

struct shell_command {
	const char *name;
	const void *commands;
	const char *help;
	shell_handler handler;
	int required;
	int optional;
};

void shell_print(const struct shell *shell, const char *format, ...);
void shell_error(const struct shell *shell, const char *format, ...);

#define SHELL_CMD_ARG(name, commands, help, handler, required, optional)                                               \
	{                                                                                                              \
		#name, (commands), (help), (handler), (required), (optional)                                           \
	}
#define SHELL_SUBCMD_SET_END SHELL_CMD_ARG(, NULL, NULL, NULL, 0, 0)
#define SHELL_STATIC_SUBCMD_SET_CREATE(name, ...) static const struct shell_command name[] = {__VA_ARGS__}
#define SHELL_CMD_REGISTER(name, commands, help, handler)                                                              \
	const struct shell_command SHELL_COMMAND_##name = SHELL_CMD_ARG(name, commands, help, handler, 0, 0)

#endif
