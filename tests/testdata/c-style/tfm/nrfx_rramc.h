/*
 * A stand-in for nrfx's nrfx_rramc.h, so that tests/c_style.py can check rram_nrf.c without Nordic's HAL: the names it
 * uses, with their types.
 */
#ifndef NRFX_RRAMC_H
#define NRFX_RRAMC_H

#include <stdbool.h>
#include <stdint.h>

void nrfx_rramc_write_enable_set(bool enable, uint32_t write_buff_size);
void nrfx_rramc_words_write(uint32_t address, void const *src, uint32_t num_words);
void nrfx_rramc_write_buffer_commit(void);
bool nrfx_rramc_write_buffer_empty_check(void);

#endif
