/*
 * A stand-in for Zephyr's zephyr/device.h, so that tests/c_style.py can check ports/tfm/ncs/ without Zephyr: the names it
 * uses, with their types.
 */
#ifndef ZEPHYR_DEVICE_H
#define ZEPHYR_DEVICE_H

struct device {
	const char *name;
};

extern const struct device console_device;
#define DT_CHOSEN(name)     name
#define DEVICE_DT_GET(node) (&console_device)

#endif
