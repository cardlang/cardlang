/*
 * rram_nrf.h - CARDLANG_FLASH's writes on Nordic's RRAM (rram_nrf.c).
 */
#ifndef CL_RRAM_NRF_H
#define CL_RRAM_NRF_H

#include <stdint.h>

/** The RRAM line, which every write covers whole. */
#define CL_RRAM_LINE 16u

/** Makes the RRAM controller finish a write in progress on a power failure, rather than abort it. */
void cl_rram_init(void);

/**
 * Writes whole lines: the address and the length are multiples of CL_RRAM_LINE. Returns once they are in the RRAM.
 */
void cl_rram_write(uint32_t address, const uint32_t *words, uint32_t length);

#endif
