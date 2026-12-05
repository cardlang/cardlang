/*
 * A stand-in for the psa_manifest/cardlang_partition.h that TF-M's build generates from the partition's manifest, so
 * that tests/c_style.py can check the partition without TF-M.
 */
#ifndef PSA_MANIFEST_CARDLANG_PARTITION_H
#define PSA_MANIFEST_CARDLANG_PARTITION_H

#define CARDLANG_SERVICE_SIGNAL 0x10u

void cardlang_partition_main(void);

#endif
