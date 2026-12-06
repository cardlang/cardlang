/*
 * A stand-in for CMSIS's Driver_Flash.h, so that tests/c_style.py can check the CARDLANG_FLASH partition without
 * TF-M: the parts of the flash driver that it uses.
 */
#ifndef DRIVER_FLASH_H
#define DRIVER_FLASH_H

#include <stdint.h>

typedef void (*ARM_Flash_SignalEvent_t)(uint32_t event);

typedef struct {
	uint32_t start;
	uint32_t end;
} ARM_FLASH_SECTOR;

typedef struct {
	ARM_FLASH_SECTOR *sector_info;
	uint32_t sector_count;
	uint32_t sector_size;
	uint32_t page_size;
	uint32_t program_unit;
	uint8_t erased_value;
} ARM_FLASH_INFO;

typedef struct {
	int32_t (*Initialize)(ARM_Flash_SignalEvent_t cb_event);
	int32_t (*ReadData)(uint32_t addr, void *data, uint32_t cnt);
	int32_t (*ProgramData)(uint32_t addr, const void *data, uint32_t cnt);
	int32_t (*EraseSector)(uint32_t addr);
	ARM_FLASH_INFO *(*GetInfo)(void);
} ARM_DRIVER_FLASH;

#endif
