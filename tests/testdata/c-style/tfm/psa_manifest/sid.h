/*
 * A stand-in for the psa_manifest/sid.h that TF-M's build generates from the partitions' manifests, so that
 * tests/c_style.py can check the TF-M HAL without TF-M.
 */
#ifndef PSA_MANIFEST_SID_H
#define PSA_MANIFEST_SID_H

#include "psa/client.h"

#define CARDLANG_FLASH_SERVICE_HANDLE ((psa_handle_t)0x40000101)
#define CARDLANG_SERVICE_HANDLE       ((psa_handle_t)0x40000100)
#define CARDLANG_SERVICE_SID          0xFFFFF100u

#endif
