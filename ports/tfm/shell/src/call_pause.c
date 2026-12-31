/*
 * call_pause.c - a pause after each call to the secure side, for boards whose USB bridge needs it
 * (CONFIG_CARDLANG_SHELL_CALL_PAUSE_MS). The linker sends every psa_call() here, TF-M's crypto API's too.
 */
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include "psa/client.h"

/* NOLINTBEGIN(readability-identifier-naming): the linker's --wrap names TF-M's function and its replacement. */
psa_status_t __real_psa_call(psa_handle_t handle, int32_t type, const psa_invec *inputs, size_t input_count,
			     psa_outvec *outputs, size_t output_count);
psa_status_t __wrap_psa_call(psa_handle_t handle, int32_t type, const psa_invec *inputs, size_t input_count,
			     psa_outvec *outputs, size_t output_count);

psa_status_t __wrap_psa_call(psa_handle_t handle, int32_t type, const psa_invec *inputs, size_t input_count,
			     psa_outvec *outputs, size_t output_count)
/* NOLINTEND(readability-identifier-naming): the linker's names end here. */
{
	psa_status_t status = __real_psa_call(handle, type, inputs, input_count, outputs, output_count);

	if (!k_is_pre_kernel()) {
		/* Only a wake-up ends a sleep early, and nothing wakes this thread. */
		(void)k_msleep(CONFIG_CARDLANG_SHELL_CALL_PAUSE_MS);
	}
	return status;
}
