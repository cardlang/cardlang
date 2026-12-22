/*
 * main.c - the non-secure application on Zephyr: it calls the CARDLANG partition, and writes what it answers on the
 * console.
 */
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "psa/client.h"
#include "psa_manifest/sid.h"
#include "cardlang_tfm.h"

/* An applet's entry in the answer of CARDLANG_TFM_APPLETS: binding, state, SHA-256, name length, name. */
#define ENTRY_STATE  1u
#define ENTRY_LENGTH 34u
#define ENTRY_NAME   35u

static uint8_t response[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];

static psa_status_t call(int32_t type, const void *request, size_t length, size_t *answered)
{
	psa_invec input = {request, length};
	psa_outvec output = {response, sizeof response};
	psa_status_t status = psa_call(CARDLANG_SERVICE_HANDLE, type, &input, 1, &output, 1);

	*answered = status == PSA_SUCCESS ? output.len : 0;
	return status;
}

int main(void)
{
	size_t length;
	psa_status_t status = call(CARDLANG_TFM_PING, "hello", sizeof "hello" - 1u, &length);

	printk("ping: status %d, %.*s\n", (int)status, (int)length, (const char *)response);

	status = call(CARDLANG_TFM_APPLETS, NULL, 0, &length);
	printk("applets: status %d\n", (int)status);
	for (size_t start = 0; start + ENTRY_NAME <= length; start += ENTRY_NAME + response[start + ENTRY_LENGTH]) {
		printk("  %.*s: binding %u, state %u\n", (int)response[start + ENTRY_LENGTH],
		       (const char *)&response[start + ENTRY_NAME], response[start], response[start + ENTRY_STATE]);
	}

	/* A test build only: the HAL's check, on new storage. */
	status = call(CARDLANG_TFM_HAL_CHECK, NULL, 0, &length);
	printk("hal check: status %d\n", (int)status);
	for (size_t index = 0; index < length; index++) {
		printk("%02x", response[index]);
	}
	printk("\nend\n");
	return 0;
}
