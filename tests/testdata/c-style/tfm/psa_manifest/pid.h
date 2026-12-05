/*
 * A stand-in for the psa_manifest/pid.h that TF-M's build generates from the partitions' manifests, so that
 * tests/c_style.py can check the partitions without TF-M.
 */
#ifndef PSA_MANIFEST_PID_H
#define PSA_MANIFEST_PID_H

#define TFM_SP_CARDLANG 444

#endif
