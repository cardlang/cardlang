/*
 * A stand-in for a TF-M platform's flash_layout.h, so that tests/c_style.py can check the CARDLANG_FLASH partition
 * without TF-M: the names it uses, with AN521's values.
 */
#ifndef FLASH_LAYOUT_H
#define FLASH_LAYOUT_H

#define FLASH_TOTAL_SIZE                  0x00400000u
#define FLASH_AREA_IMAGE_SECTOR_SIZE      0x1000u
#define FLASH_OTP_NV_COUNTERS_AREA_OFFSET 0x00100000u
#define FLASH_OTP_NV_COUNTERS_AREA_SIZE   0x2000u
#define TFM_HAL_FLASH_PROGRAM_UNIT        0x1u
#define FLASH_DEV_NAME                    Driver_FLASH0

#endif
