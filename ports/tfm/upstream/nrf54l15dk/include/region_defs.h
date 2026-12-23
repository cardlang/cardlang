/*
 * region_defs.h - the nRF54L15-DK's memory regions, with less RAM for the secure side.
 *
 * TF-M 2.3.1 gives each side half of the 256 KiB. A test build of the CARDLANG partition needs most of that, but one
 * without the test calls doesn't, and the rest is the normal world's. This header comes before the platform's, on both
 * sides (ports/tfm/upstream/build.sh), includes it, and changes only the split: the platform defines its other regions
 * from S_DATA_SIZE, in macros that take its value where they're used.
 */
#ifndef CARDLANG_NRF54L15_REGION_DEFS_H
#define CARDLANG_NRF54L15_REGION_DEFS_H

#include_next "region_defs.h"

#ifndef CARDLANG_TFM_TEST_BUILD
/* 80 KiB of the 256, in whole 4 KiB regions of the MPC. The link fails if the secure side needs more. */
#undef S_DATA_SIZE
#define S_DATA_SIZE (0x14000)
#endif

#endif
