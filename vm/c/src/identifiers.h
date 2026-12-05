/*
 * identifiers.h - the single identifier space of keys, operations and resources (PLT-20, PLT-22), and the table of
 * multi-part operations (BP-14, BP-31).
 *
 * Keys are the HAL's, and so are the test catalog's resources. The operations are in the VM's table, with their
 * contexts in the resource area (HAL-26, HAL-27).
 */
#ifndef CL_IDENTIFIERS_H
#define CL_IDENTIFIERS_H

#include "native_result.h"

/* Sets of key types, as masks of bits by cl_key_type. */
#define CL_KEY_TYPES_ANY        0x1FU
#define CL_KEY_TYPES_AES        ((1U << CL_KEY_AES128) | (1U << CL_KEY_AES256))
#define CL_KEY_TYPES_EC_PRIVATE (1U << CL_KEY_EC_P256_PRIVATE)
#define CL_KEY_TYPES_EC         ((1U << CL_KEY_EC_P256_PRIVATE) | (1U << CL_KEY_EC_P256_PUBLIC))
#define CL_KEY_TYPES_HMAC       (1U << CL_KEY_HMAC256)

/* The OperationLifetime that ends with the command (BP-14). */
enum {
	CL_LIFETIME_COMMAND = 0
};

/** The slot of the operation with this identifier, or -1. */
int cl_find_operation(const cl_vm *vm, uint32_t id);

/** Whether a key, an operation or a resource has this identifier. */
bool cl_is_id_in_use(cl_vm *vm, uint32_t id);

/**
 * Checks that id is a key of one of the types in allowed, and gives its type if type isn't NULL. Returns 0, or
 * CL_ERR_NOT_FOUND if nothing has the identifier, or CL_ERR_WRONG_RESOURCE.
 */
int cl_require_key(cl_vm *vm, uint32_t id, uint32_t allowed, cl_key_type *type);

/**
 * Finds the slot of the operation id. Returns 0, or CL_ERR_NOT_FOUND if nothing has the identifier, or
 * CL_ERR_WRONG_RESOURCE.
 */
int cl_require_operation(cl_vm *vm, uint32_t id, int *slot);

/** The HAL's context of the operation in slot. */
void *cl_operation_context(cl_vm *vm, int slot);

/** Aborts the operation in slot, and frees the slot. */
void cl_drop_operation(cl_vm *vm, int slot);

#endif
