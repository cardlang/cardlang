/*
 * A stand-in for nrfx's hal/nrf_rramc.h, so that tests/c_style.py can check rram_nrf.c without Nordic's HAL: the names
 * it uses, with their types.
 */
#ifndef NRF_RRAMC_H
#define NRF_RRAMC_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	uint32_t config;
} NRF_RRAMC_Type;

typedef struct {
	bool mode_write;
	uint8_t write_buff_size;
} nrf_rramc_config_t;

typedef struct {
	uint16_t access_timeout;
	bool abort_on_pof;
} nrf_rramc_power_t;

extern NRF_RRAMC_Type rramc;
#define NRF_RRAMC (&rramc)

void nrf_rramc_config_get(NRF_RRAMC_Type const *p_reg, nrf_rramc_config_t *p_config);
void nrf_rramc_config_set(NRF_RRAMC_Type *p_reg, nrf_rramc_config_t const *p_config);
void nrf_rramc_power_config_get(NRF_RRAMC_Type const *p_reg, nrf_rramc_power_t *p_config);
void nrf_rramc_power_config_set(NRF_RRAMC_Type *p_reg, nrf_rramc_power_t const *p_config);
bool nrf_rramc_ready_check(NRF_RRAMC_Type const *p_reg);

#endif
