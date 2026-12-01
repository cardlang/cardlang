/*
 * hal_check.h - one fixed sequence of HAL calls, the same on every HAL, so that two HALs can be compared.
 *
 * The check calls every function of cl_hal.h, with the deterministic generator of the test hook (HAL-31), and records
 * each call's status and output. It reports, for each section, the number of calls and a hash of what they returned.
 * Two HALs that agree on every section compute the same results; the sizes and limits of a HAL are left out, since
 * they differ by design.
 */
#ifndef CL_HAL_CHECK_H
#define CL_HAL_CHECK_H

#include "cl_hal.h"
#include "cl_hal_test.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    cl_hal *hal;                     /* bound to an application with a new, empty partition of at least 4096 bytes */
    void (*restart)(void *ctx);      /* the device starts again: what was in RAM is lost, and storage recovers */
    void *ctx;
} cl_hal_check_target;

/* Runs the check. The report is text: one line per section, "name calls hash", the hash in 16 hex digits, followed by
 * " call=status" for each call of the section that didn't return CL_OK, counting from 0, the status in 4 hex digits.
 * Returns its length, or 0 if cap is too small. */
uint32_t cl_hal_check(const cl_hal_check_target *t, char *report, uint32_t cap);

#ifdef __cplusplus
}
#endif

#endif
