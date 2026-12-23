/*
 * rram_nrf.c - CARDLANG_FLASH's writes on Nordic's RRAM (the nRF54L series), for the journal's overwrite mode
 * (ports/journal/README.md JNL-31).
 *
 * The RRAM is written in 16-byte lines, each with its own error-correcting code, and every write rewrites its whole
 * line. Writing 4 bytes at a time, as TF-M's flash driver does, would write a line 4 times, and a power cut in the
 * middle of one could damage the other words of that line. Here the RRAM controller collects a line in its write
 * buffer, which writes it whole once the next line starts, and the buffer is committed at the end of each request.
 * On a power failure, the controller finishes the write in progress rather than abort it.
 */
#include "rram_nrf.h"

#include <hal/nrf_rramc.h>
#include <nrfx_rramc.h>

/* The write buffer holds one line: a line reaches the RRAM whole, and only once. */
#define BUFFER_LINES 1u

#define WORD_SIZE 4u

void cl_rram_init(void)
{
	nrf_rramc_power_t power;
	nrf_rramc_power_config_get(NRF_RRAMC, &power);
	power.abort_on_pof = false;
	nrf_rramc_power_config_set(NRF_RRAMC, &power);
}

void cl_rram_write(uint32_t address, const uint32_t *words, uint32_t length)
{
	nrf_rramc_config_t previous;
	nrf_rramc_config_get(NRF_RRAMC, &previous);
	nrfx_rramc_write_enable_set(true, BUFFER_LINES);
	nrfx_rramc_words_write(address, words, length / WORD_SIZE);
	nrfx_rramc_write_buffer_commit();
	while (!nrfx_rramc_write_buffer_empty_check() || !nrf_rramc_ready_check(NRF_RRAMC)) {
	}
	nrf_rramc_config_set(NRF_RRAMC, &previous);
}
