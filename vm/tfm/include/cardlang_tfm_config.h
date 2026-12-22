/*
 * cardlang_tfm_config.h - TF-M's component options that the CARDLANG partition needs (PROJECT_CONFIG_HEADER_FILE).
 */
#ifndef CARDLANG_TFM_CONFIG_H
#define CARDLANG_TFM_CONFIG_H

/*
 * The persistent keys are files of the internal trusted storage. Its default of 10, for all applets together, is less
 * than the profile promises each (BP-25). 4 applets have 8 each, and one can replace all of its own in a transaction,
 * which holds the old ones until it commits: 40.
 */
#define ITS_NUM_ASSETS 40

#endif
