/*
 * A stand-in for the psa_manifest/cardlang_flash.h that TF-M's build generates from the partition's manifest, so that
 * tests/c_style.py can check the partition without TF-M.
 */
#ifndef PSA_MANIFEST_CARDLANG_FLASH_H
#define PSA_MANIFEST_CARDLANG_FLASH_H

#define CARDLANG_FLASH_SERVICE_SIGNAL 0x10u

void cardlang_flash_main(void);

#endif
