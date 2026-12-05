/*
 * native_result.h - what the functions of the native library return: 0 for success, a trap code (vm_internal.h), or a
 * platform error.
 */
#ifndef CL_NATIVE_RESULT_H
#define CL_NATIVE_RESULT_H

#include "vm_internal.h"

/* Marks a platform error, so that it can't be taken for a trap code. */
#define CL_PLATFORM_ERROR 0x10000

/* HAL statuses below this are platform errors, and those from it on are traps (HAL-7). */
#define CL_FIRST_TRAP_STATUS 0x0100U

/** The result for a platform error, such as CL_ERR_MALFORMED. */
static inline int cl_error(cl_status error)
{
	return CL_PLATFORM_ERROR | (int)error;
}

static inline bool cl_is_error(int result)
{
	return (result & CL_PLATFORM_ERROR) != 0;
}

/** A HAL status as a result (BC-37). */
int cl_status_result(cl_status status);

#endif
