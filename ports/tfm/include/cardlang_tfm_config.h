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

/*
 * The crypto library's heap: the size in TF-M's medium profile, where the default is 12 KiB. The most that all of the
 * partition's tests use is 5,676 bytes.
 */
#define CRYPTO_ENGINE_BUF_SIZE 0x2080

#endif
