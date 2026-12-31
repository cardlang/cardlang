/*
 * fuzz_commands.c - the shell's `fuzz` command (CONFIG_CARDLANG_SHELL_FUZZ): calls to the partition that no honest
 * program makes, to test that each comes back. A call that restarts the device shows by the shell's banner, and the
 * last line before it says which it was.
 *
 * It's for tests alone, because what a malformed call happens to say can still be a valid command of the vault.
 */
#include <errno.h>
#include <limits.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include "cardlang_tfm.h"
#include "psa/client.h"
#include "psa_manifest/sid.h"
#include "shell_vault.h"

#define TWO_ARGUMENTS 3

/* The place of the second argument, how many calls to send. */
#define COUNT_ARGUMENT 2

/* The types of calls that are tried: those of the service, and a few beyond on each side. */
#define LOWEST_TYPE  (-2)
#define HIGHEST_TYPE 20

/* A PSA call has at most this many vectors, inputs and outputs together. The fuzzer goes one over. */
#define MAX_VECTORS 4U

/* Larger than the partition's largest request. */
#define BUFFER_SIZE 4096U

/* How often the shell says which call is next. */
#define PROGRESS_STEP 1000U

/* The time a line has to leave the device before the call it names is made. */
#define LINE_TIME_MS 20

/* One in this many calls is a well-formed command to the vault with random bytes in it, and one in this many of the
 * other calls' vectors has a bad address. */
#define COMMANDS_IN 3U
#define BAD_BASE_IN 6U

/* One in this many calls goes to the partition's flash service, which refuses the normal world. */
#define FLASH_CALLS_IN 16U

/* Marsaglia's xorshift, whose shifts these are. */
#define SHIFT_LEFT  13U
#define SHIFT_RIGHT 17U
#define SHIFT_LAST  5U

/* Knuth's multiplier, which spreads the indices over the seeds. */
#define SEED_FACTOR 2654435761U

static uint32_t random_state;
static uint8_t input_bytes[BUFFER_SIZE];
static uint8_t output_bytes[BUFFER_SIZE];

/* A call to the partition. */
typedef struct {
	psa_handle_t service;
	int32_t type;
	psa_invec inputs[MAX_VECTORS + 1U];
	size_t input_count;
	psa_outvec outputs[MAX_VECTORS + 1U];
	size_t output_count;
} fuzz_call;

static uint32_t next_random(void)
{
	random_state ^= random_state << SHIFT_LEFT;
	random_state ^= random_state >> SHIFT_RIGHT;
	random_state ^= random_state << SHIFT_LAST;
	return random_state;
}

/* A number below a limit. */
static uint32_t below(uint32_t limit)
{
	return next_random() % limit;
}

/* NOLINTBEGIN(readability-magic-numbers): the odds, lengths, addresses and bytes to try are test data. */

/* Lengths at and around the limits of the service, and ones that overflow a sum. */
static size_t pick_length(void)
{
	static const size_t lengths[] = {
		0,
		1,
		2,
		3,
		4,
		5,
		8,
		12,
		32,
		64,
		65,
		CARDLANG_TFM_MAX_MSG - 1U,
		CARDLANG_TFM_MAX_MSG,
		CARDLANG_TFM_MAX_MSG + 1U,
		CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM,
		CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM + 1U,
		BUFFER_SIZE,
	};

	return below(2) == 0U ? lengths[below(ARRAY_SIZE(lengths))] : below(BUFFER_SIZE + 1U);
}

/* Addresses that the normal world may not use, or that don't exist. */
static void *pick_bad_address(void)
{
	static const uintptr_t addresses[] = {
		0,
		1,
		CONFIG_CARDLANG_SECURE_ADDRESS,
		CONFIG_CARDLANG_SECURE_ADDRESS + 1U,
		CONFIG_CARDLANG_SECURE_ADDRESS - 4U,
		UINTPTR_MAX,
		UINTPTR_MAX - 3U,
#ifdef CONFIG_CARDLANG_SHELL_FUZZ_NO_MEMORY
		INTPTR_MAX,
#endif
	};

	return (void *)addresses[below(ARRAY_SIZE(addresses))];
}

static size_t pick_bad_length(void)
{
	static const size_t lengths[] = {0, 1, 4, 64, BUFFER_SIZE, SIZE_MAX, SIZE_MAX - 3U, SIZE_MAX / 2U};

	return lengths[below(ARRAY_SIZE(lengths))];
}

static void fill_input(void)
{
	for (size_t i = 0; i < sizeof input_bytes; i++) {
		input_bytes[i] = (uint8_t)next_random();
	}
	/* Often a small number first, such as an applet's or a log sector's, and zeros behind it. */
	if (below(2) == 0U) {
		input_bytes[0] = (uint8_t)below(4);
		memset(&input_bytes[1], 0, below(12));
	}
}

static void pick_vectors(fuzz_call *call)
{
	call->type =
		below(16) == 0U ? (int32_t)next_random() : (int32_t)below(HIGHEST_TYPE - LOWEST_TYPE + 1) + LOWEST_TYPE;
	call->input_count = below(MAX_VECTORS + 2U);
	call->output_count = below(MAX_VECTORS + 2U);
	/* Most calls have at most one input and two outputs, as the service wants them, and come further. */
	if (below(4) != 0U) {
		call->input_count = below(2);
		call->output_count = below(3);
	}
	for (size_t i = 0; i < ARRAY_SIZE(call->inputs); i++) {
		bool is_bad = below(BAD_BASE_IN) == 0U;

		call->inputs[i].base = is_bad ? pick_bad_address() : input_bytes;
		call->inputs[i].len = is_bad ? pick_bad_length() : pick_length();
		is_bad = below(BAD_BASE_IN) == 0U;
		call->outputs[i].base = is_bad ? pick_bad_address() : output_bytes;
		call->outputs[i].len = is_bad ? pick_bad_length() : pick_length();
	}
}

/* A command to the vault: its applet, a capacity, a command byte, a CBOR map's head, then anything. */
static void pick_command(fuzz_call *call, uint8_t applet)
{
	static const uint8_t commands[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x10, 0x11,
					   0x20, 0x21, 0x22, 0x30, 0x32, 0x40, 0x41};
	static const uint8_t heads[] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xB8, 0xBF, 0x40};
	static const uint8_t values[] = {0x00, 0x01, 0x18, 0x1A, 0x41, 0x58, 0x59, 0x5A, 0x5B, 0x5F, 0x60, 0x78, 0xFF};
	uint8_t *next = input_bytes;

	*next++ = applet;
	*next++ = (uint8_t)next_random();
	*next++ = (uint8_t)below(16);
	*next++ = commands[below(sizeof commands)];
	*next++ = heads[below(sizeof heads)];
	*next++ = (uint8_t)(below(3) + 1U);
	*next++ = values[below(sizeof values)];
	call->type = CARDLANG_TFM_COMMAND;
	call->inputs[0] = (psa_invec){input_bytes, below(80)};
	call->input_count = 1;
	call->outputs[0] = (psa_outvec){output_bytes, pick_length()};
	call->outputs[1] = (psa_outvec){output_bytes, below(6)};
	call->output_count = below(2) + 1U;
}

/* NOLINTEND(readability-magic-numbers): the test data ends here. */

/* Whether the partition still answers a plain call. */
static bool is_alive(void)
{
	psa_outvec output = {output_bytes, sizeof output_bytes};

	return psa_call(CARDLANG_SERVICE_HANDLE, CARDLANG_TFM_PING, NULL, 0, &output, 1) == PSA_SUCCESS &&
	       output.len == sizeof CARDLANG_TFM_HELLO - 1U;
}

/* Whether a call was refused before it reached a service: by TF-M, which knows who may call it, or by the PSA client in
 * the normal world, which doesn't pass on a call with a wrong type or too many vectors. */
static bool is_turned_away(psa_status_t status)
{
	return status == PSA_ERROR_CONNECTION_REFUSED || status == PSA_ERROR_PROGRAMMER_ERROR;
}

/* A call that restarts the device leaves no other trace, so with v each is printed before it's made. */
static void print_call(const struct shell *shell, uint32_t index, const fuzz_call *call)
{
	shell_print(shell,
		    "call %u: %s, type %d, %u inputs, %u outputs, first lengths %u and %u, first addresses %p and %p",
		    (unsigned int)index, call->service == CARDLANG_SERVICE_HANDLE ? "partition" : "flash service",
		    (int)call->type, (unsigned int)call->input_count, (unsigned int)call->output_count,
		    (unsigned int)call->inputs[0].len, (unsigned int)call->outputs[0].len, call->inputs[0].base,
		    call->outputs[0].base);
}

/* The call with an index. The same index always gives the same call, so each can be sent again alone. */
static void pick_call(fuzz_call *call, uint32_t index, uint8_t applet)
{
	random_state = (index + 1U) * SEED_FACTOR;
	fill_input();
	if (below(COMMANDS_IN) == 0U) {
		pick_command(call, applet);
	} else {
		pick_vectors(call);
	}
	call->service = below(FLASH_CALLS_IN) == 0U ? CARDLANG_FLASH_SERVICE_HANDLE : CARDLANG_SERVICE_HANDLE;
	/* A cut would restart the device, as it should. */
	if (call->type == CARDLANG_TFM_CUT) {
		call->type = CARDLANG_TFM_PING;
	}
}

/* Sends the calls from one index on. */
static int fuzz(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint32_t first;
	uint32_t count;
	uint32_t passed = 0;
	const cl_vault *vault = cl_shell_vault(shell);
	bool is_verbose = argument_count > TWO_ARGUMENTS;

	if (vault == NULL || !cl_shell_read_number(shell, arguments[1], &first) ||
	    !cl_shell_read_number(shell, arguments[COUNT_ARGUMENT], &count)) {
		return -EINVAL;
	}
	for (uint32_t index = first; index < first + count; index++) {
		static fuzz_call call;
		psa_status_t status;

		pick_call(&call, index, vault->applet);
		if (is_verbose) {
			print_call(shell, index, &call);
			(void)k_msleep(LINE_TIME_MS);
		} else if (index % PROGRESS_STEP == 0U) {
			shell_print(shell, "from call %u", (unsigned int)index);
		}
		status = psa_call(call.service, call.type, call.inputs, call.input_count, call.outputs,
				  call.output_count);
		passed += status == PSA_SUCCESS ? 1U : 0U;
		if (call.service == CARDLANG_FLASH_SERVICE_HANDLE && !is_turned_away(status)) {
			print_call(shell, index, &call);
			shell_error(shell, "The flash service answered this call with %d.", (int)status);
			return -EACCES;
		}
		if (!is_alive()) {
			print_call(shell, index, &call);
			shell_error(shell, "The partition doesn't answer after this call.");
			return -EIO;
		}
	}
	shell_print(shell, "%u calls sent, %u accepted, and the partition answers.", (unsigned int)count,
		    (unsigned int)passed);
	return 0;
}

SHELL_CMD_ARG_REGISTER(fuzz, NULL, "<first> <count> [v]: send malformed calls, and print each before if v is given",
		       fuzz, TWO_ARGUMENTS, 1);
