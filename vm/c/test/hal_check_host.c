/*
 * hal_check_host.c - the HAL check (hal_check.h) on the host HAL, with its storage in the journal: prints the report.
 * tests/tfm_hal_check.py compares it with the report of the HAL on TF-M.
 */
#include <stdio.h>
#include <stdlib.h>
#include "hal_check.h"
#include "hal_host.h"

static void restart(void *ctx) { cl_host_restart((cl_hal *)ctx); }

int main(void) {
    static char report[2048];
    cl_hal *hal = malloc(sizeof *hal);
    if (hal == NULL || !cl_host_hal_init(hal)) return 2;
    cl_host_use_journal(hal);
    cl_host_create_partition(hal, 4096);
    cl_hal_check_target t = {hal, restart, hal};
    uint32_t n = cl_hal_check(&t, report, sizeof report);
    free(hal);
    if (n == 0) return 1;
    fputs(report, stdout);
    return 0;
}
