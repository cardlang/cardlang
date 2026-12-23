/*
 * region_defs.h - the nRF54L15-DK's memory regions, with more RAM for the secure side.
 *
 * TF-M 2.3.1 gives each side half of the 256 KiB, and the test build of the CARDLANG partition needs more than 128 KiB.
 * This header comes before the platform's, on both sides (ports/tfm/upstream/build.sh), includes it, and changes only
 * the split: the platform defines its other regions from S_DATA_SIZE, in macros that take its value where they're used.
 */
#ifndef CARDLANG_NRF54L15_REGION_DEFS_H
#define CARDLANG_NRF54L15_REGION_DEFS_H

#include_next "region_defs.h"

/* 192 KiB of the 256: the non-secure image of the bridge uses about 32 KiB of what's left. */
#undef S_DATA_SIZE
#define S_DATA_SIZE (0x30000)

#endif
