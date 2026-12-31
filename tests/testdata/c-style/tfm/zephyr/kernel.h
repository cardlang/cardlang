/*
 * A stand-in for Zephyr's zephyr/kernel.h, so that tests/c_style.py can check ports/tfm/ncs/ and ports/tfm/shell/
 * without Zephyr: the names they use, with their types.
 */
#ifndef ZEPHYR_KERNEL_H
#define ZEPHYR_KERNEL_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	int64_t ticks;
} k_timeout_t;

#define K_FOREVER      ((k_timeout_t){-1})
#define K_NO_WAIT      ((k_timeout_t){0})
#define K_MSEC(length) ((k_timeout_t){length})

int32_t k_msleep(int32_t length_ms);
bool k_is_pre_kernel(void);

struct k_sem {
	unsigned int count;
	unsigned int limit;
};

#define K_SEM_DEFINE(name, initial, most) struct k_sem name = {initial, most}

int k_sem_take(struct k_sem *sem, k_timeout_t timeout);
void k_sem_give(struct k_sem *sem);

#endif
