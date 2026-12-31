/*
 * journal_calls.h - the calls of a demo build (CARDLANG_TFM_DEMO), which show the storage journal and cut the power in
 * the middle of a commit. cardlang_tfm.h describes them.
 */
#ifndef CL_JOURNAL_CALLS_H
#define CL_JOURNAL_CALLS_H

#include "psa/service.h"
#include "hal_tfm.h"

/** CARDLANG_TFM_JOURNAL. PSA_ERROR_STORAGE_FAILURE if the flash failed, after which the store can't go on. */
psa_status_t cl_tfm_show_journal(cl_tfm_store *store, const psa_msg_t *msg);

/** CARDLANG_TFM_CUT: arms the cut. */
psa_status_t cl_tfm_cut_commit(cl_tfm_store *store, const psa_msg_t *msg);

#endif
