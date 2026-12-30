/* A stand-in for Zephyr's header: what ports/tfm/shell/ uses of it. */
#ifndef STAND_IN_ZEPHYR_SHELL_H
#define STAND_IN_ZEPHYR_SHELL_H

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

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

enum shell_color {
	SHELL_NORMAL
};

void shell_fprintf(const struct shell *shell, enum shell_color color, const char *format, ...);
void shell_print(const struct shell *shell, const char *format, ...);
void shell_error(const struct shell *shell, const char *format, ...);
void shell_readline_prompt_set(const struct shell *shell, const char *prompt);
int shell_readline(const struct shell *shell, uint8_t *line, size_t size, k_timeout_t timeout);
unsigned long shell_strtoul(const char *text, int base, int *error);

#define SHELL_CMD_ARG(name, commands, help, handler, required, optional)                                               \
	{#name, (commands), (help), (handler), (required), (optional)}
#define SHELL_SUBCMD_SET_END                      SHELL_CMD_ARG(, NULL, NULL, NULL, 0, 0)
#define SHELL_STATIC_SUBCMD_SET_CREATE(name, ...) static const struct shell_command name[] = {__VA_ARGS__}
#define SHELL_CMD_REGISTER(name, commands, help, handler)                                                              \
	const struct shell_command SHELL_COMMAND_##name = SHELL_CMD_ARG(name, commands, help, handler, 0, 0)
#define SHELL_CMD_ARG_REGISTER(name, commands, help, handler, required, optional)                                      \
	const struct shell_command SHELL_COMMAND_##name =                                                              \
		SHELL_CMD_ARG(name, commands, help, handler, required, optional)

#endif
