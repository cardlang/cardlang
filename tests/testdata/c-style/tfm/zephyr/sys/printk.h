/*
 * A stand-in for Zephyr's zephyr/sys/printk.h, so that tests/c_style.py can check vm/tfm/ncs/ without Zephyr.
 */
#ifndef ZEPHYR_SYS_PRINTK_H
#define ZEPHYR_SYS_PRINTK_H

void printk(const char *format, ...);

#endif
