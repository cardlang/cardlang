/*
 * applets.h - the applets built into the firmware. The build generates the table from the images CARDLANG_TFM_IMAGES
 * names (CMakeLists.txt). The images are trusted because the firmware is, through secure boot.
 */
#ifndef CARDLANG_APPLETS_H
#define CARDLANG_APPLETS_H

#include <stdbool.h>
#include <stdint.h>

#define CARDLANG_APPLET_SHA256 32u

typedef struct {
	/* The image's file name, without its extension. */
	const char *name;
	const uint8_t *image;
	uint32_t size;
	/* Of the image: the host checks that it runs the image it means. */
	uint8_t sha256[CARDLANG_APPLET_SHA256];
	/* Its session starts when the device does, and the normal world can't end it (CARDLANG_TFM_BOOT_SESSIONS). */
	bool session_at_boot;
} cardlang_applet;

extern const cardlang_applet CARDLANG_APPLETS[];
extern const uint32_t CARDLANG_APPLET_COUNT;

#endif
