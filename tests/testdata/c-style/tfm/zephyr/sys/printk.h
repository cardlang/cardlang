/* A stand-in for Zephyr's header: what ports/tfm/shell/ uses of it. */
#ifndef STAND_IN_ZEPHYR_PRINTK_H
#define STAND_IN_ZEPHYR_PRINTK_H

#include <stddef.h>

void printk(const char *format, ...);
int snprintk(char *text, size_t size, const char *format, ...);

#endif
