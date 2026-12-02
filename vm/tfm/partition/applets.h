/*
 * applets.h - the applets built into the firmware. The build generates the table from the images CARDLANG_TFM_IMAGES
 * names (CMakeLists.txt). The images are trusted because the firmware is, through secure boot.
 */
#ifndef CARDLANG_APPLETS_H
#define CARDLANG_APPLETS_H

#include <stdint.h>

typedef struct {
    const char *name;                /* the image's file name, without its extension */
    const uint8_t *image;
    uint32_t size;
    uint8_t sha256[32];              /* of the image: the host checks that it runs the image it means */
} cardlang_applet;

extern const cardlang_applet cardlang_applets[];
extern const uint32_t cardlang_applet_count;

#endif
