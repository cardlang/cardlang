/*
 * A stand-in for the cardlang_applet_sizes.h that ports/tfm/partition/applets.cmake generates from the applets' images,
 * so that tests/c_style.py can check the partition without TF-M.
 */
#ifndef CARDLANG_APPLET_SIZES_H
#define CARDLANG_APPLET_SIZES_H

#define CARDLANG_APPLET_SLOTS 1u
#define CARDLANG_APPLET_AREAS 1024u

#endif
