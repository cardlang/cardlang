/* A stand-in for Zephyr's header: what ports/tfm/shell/ uses of it. */
#ifndef STAND_IN_ZEPHYR_PRINTK_H
#define STAND_IN_ZEPHYR_PRINTK_H

void printk(const char *format, ...);

#endif
