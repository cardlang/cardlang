/* A stand-in for TF-M's psa/internal_trusted_storage.h: what ports/tfm/shell/ uses of it. */
#ifndef PSA_INTERNAL_TRUSTED_STORAGE_H
#define PSA_INTERNAL_TRUSTED_STORAGE_H

#include <stddef.h>
#include <stdint.h>

#include "psa/crypto.h"

typedef uint64_t psa_storage_uid_t;
typedef uint32_t psa_storage_create_flags_t;

#define PSA_STORAGE_FLAG_NONE 0u

psa_status_t psa_its_set(psa_storage_uid_t uid, size_t length, const void *data, psa_storage_create_flags_t flags);
psa_status_t psa_its_get(psa_storage_uid_t uid, size_t offset, size_t size, void *data, size_t *length);

#endif
