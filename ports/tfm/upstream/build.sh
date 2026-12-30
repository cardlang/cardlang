#!/usr/bin/env bash
# Builds TF-M with the CARDLANG partition, and the non-secure bridge, for QEMU's MPS2 AN521 or the nRF54L15-DK.
#
#   TFM_PATH=<trusted-firmware-m> TFM_TESTS_PATH=<tf-m-tests> [CARDLANG_TFM_IMAGES="<a.clvm>;<b.clvm>"] \
#       ports/tfm/upstream/build.sh [<build folder>]
#
# CARDLANG_TFM_IMAGES names the applets built into the partition, images from `clc build --no-debug`.
# CARDLANG_TFM_BOOT_SESSIONS names those whose sessions the secure side runs, such as device-vault. CARDLANG_TFM_TEST=ON
# makes a build for the test harness, and CARDLANG_TFM_DEMO=ON one for a demonstration of the storage journal, each with
# calls that a product must not have (ports/tfm/README.md). CARDLANG_TFM_BUILD_TYPE is CMake's build type, Release by default; MinSizeRel makes the smallest firmware. CARDLANG_TFM_OVERWRITE=ON makes the
# journal's region act as overwrite memory, as RRAM and MRAM, written in 16-byte lines and never erased.
#
# CARDLANG_TFM_PLATFORM chooses the platform: an521, the default, nrf54l15 for Nordic's nRF54L15-DK, or
# nrf54l15-connectkit for Makerdiary's nRF54L15 Connect Kit. For the nRF54L15,
# TF-M 2.3.1 needs three things it doesn't do itself: Nordic's HAL at nrfx-4.2.1, since the nrfx-4.0.1 it pins lacks the
# KMU driver its platform builds; no BL2, which its platform turns off; and a non-secure platform file of ours
# (nrf54l15dk/), which it doesn't install. That folder also gives the secure side 80 KiB of the 256 KiB of RAM, where
# the platform gives it half. A test build keeps the half, since it needs more. Its RRAM is overwrite memory, so CARDLANG_TFM_OVERWRITE is on by
# default there. Every byte of the RRAM belongs to an area of the platform's, so the journal's region is the last
# 128 KiB of the secure image's area, which the image must not reach: the script checks it. The Connect Kit has the same
# chip, but bridges only UARTE30 to USB, which the DK's target gives the secure side: there, the non-secure bridge takes
# UARTE30 without flow control (nrf54l15-connectkit/), and the secure side has no UART. Its log is off in
# these builds anyway.
#
# A panic must restart the device, not halt it, because that's how the partition ends after a fatal failure. TF-M's Debug
# build type would halt, so the option is set here.
#
# Both checkouts are of TF-M 2.3.1, and Arm's GNU toolchain and TF-M's Python tools must be on the path
# (ports/tfm/README.md). The TF-M checkout is a git one: the script applies the fixes in patches/ to it, once, which a
# real chip needs (QEMU's RAM starts at zero and hides them). The build folder defaults to ports/tfm/upstream/build. It ends with <build folder>/spe/bin/bl2.axf and
# <build folder>/ns/bin/tfm_s_ns_signed.bin, which tests/tfm_hello.py starts on QEMU.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
port=$(dirname "$here")
: "${TFM_PATH:?set TFM_PATH to a trusted-firmware-m checkout}"
: "${TFM_TESTS_PATH:?set TFM_TESTS_PATH to a tf-m-tests checkout}"
out=$(mkdir -p "${1:-$here/build}" && cd "${1:-$here/build}" && pwd)

platform=${CARDLANG_TFM_PLATFORM:-an521}
ns_options=()
case "$platform" in
    an521) platform_options=(-DTFM_PLATFORM=arm/mps2/an521) ;;
    nrf54l15 | nrf54l15-connectkit)
        journal_region=0x60000
        platform_options=(-DTFM_PLATFORM=nordic_nrf/nrf54l15dk_nrf54l15_cpuapp -DHAL_NORDIC_VERSION=nrfx-4.2.1
            -DCARDLANG_TFM_FLASH_OFFSET=$journal_region)
        ns_options+=(-DCARDLANG_TFM_TEST="${CARDLANG_TFM_TEST:-OFF}")
        if [ "$platform" = nrf54l15-connectkit ]; then
            platform_options+=(-DSECURE_UART1=OFF)
            ns_options+=(-DCARDLANG_NRF_NS_UART=30)
        fi
        : "${CARDLANG_TFM_OVERWRITE:=ON}"
        ;;
    *) echo "CARDLANG_TFM_PLATFORM is an521, nrf54l15 or nrf54l15-connectkit, not $platform" >&2; exit 1 ;;
esac

# Fixes TF-M 2.3.1 needs on a real chip (patches/), each applied to the checkout unless it's already there.
for patch in "$here"/patches/*.patch; do
    if ! git -C "$TFM_PATH" apply --reverse --check "$patch" 2>/dev/null; then
        git -C "$TFM_PATH" apply "$patch"
    fi
done

# On the nRF54L15, every object file of a build folder that read the platform's region_defs.h must have read ours before
# it. If the code that sets the chip's protection used the platform's split of the RAM, and the linker ours, the normal
# world could reach some of the secure RAM, or not all of its own.
check_region_defs() {
    ninja -C "$1" -t deps | awk '
        function check() { if (theirs) { read++; if (!ours) { print "not our region_defs.h: " object; bad = 1 } } }
        /^[^ ].*: #deps/ { check(); object = $1; ours = theirs = 0 }
        /^ .*\/common\/nrf54l15\/partition\/region_defs\.h$/ { theirs = 1 }
        /^ .*\/(nrf54l15dk\/include|cardlang)\/region_defs\.h$/ { ours = 1 }
        END { check(); if (!read) print "no object file read region_defs.h"; exit bad || !read }' >&2
}

cmake -S "$TFM_PATH" -B "$out/spe" -G Ninja \
    "${platform_options[@]}" \
    -DTFM_TOOLCHAIN_FILE="$TFM_PATH/toolchain_GNUARM.cmake" \
    -DCMAKE_BUILD_TYPE="${CARDLANG_TFM_BUILD_TYPE:-Release}" \
    -DTFM_ISOLATION_LEVEL=2 \
    -DCONFIG_TFM_HALT_ON_CORE_PANIC=OFF \
    -DTFM_PARTITION_CRYPTO=ON \
    -DTFM_PARTITION_INTERNAL_TRUSTED_STORAGE=ON \
    -DPROJECT_CONFIG_HEADER_FILE="$port/include/cardlang_tfm_config.h" \
    -DTFM_EXTRA_MANIFEST_LIST_FILES="$port/partition/manifest_list.yaml" \
    -DTFM_EXTRA_PARTITION_PATHS="$port/partition" \
    -DCARDLANG_TFM_IMAGES="${CARDLANG_TFM_IMAGES:-}" \
    -DCARDLANG_TFM_BOOT_SESSIONS="${CARDLANG_TFM_BOOT_SESSIONS:-}" \
    -DCARDLANG_TFM_TEST="${CARDLANG_TFM_TEST:-OFF}" \
    -DCARDLANG_TFM_DEMO="${CARDLANG_TFM_DEMO:-OFF}" \
    -DCARDLANG_TFM_OVERWRITE="${CARDLANG_TFM_OVERWRITE:-OFF}" \
    -DCONFIG_TFM_SOURCE_PATH="$TFM_PATH"
cmake --build "$out/spe" -- install
if [ "$platform" != an521 ]; then
    check_region_defs "$out/spe"
    if [ "$(stat -c %s "$out/spe/bin/tfm_s.bin")" -gt $((journal_region)) ]; then
        echo "the secure image reaches the journal's region at $journal_region" >&2
        exit 1
    fi
    cp "$here/nrf54l15dk/ns/CMakeLists.txt" "$out/spe/api_ns/platform/CMakeLists.txt"
    mkdir -p "$out/spe/api_ns/platform/cardlang"
    cp "$here/nrf54l15dk/include/region_defs.h" "$out/spe/api_ns/platform/cardlang/"
    rm -f "$out/spe/api_ns/platform/cardlang/RTE_Device.h"
    if [ "$platform" = nrf54l15-connectkit ]; then
        cp "$here/nrf54l15-connectkit/include/RTE_Device.h" "$out/spe/api_ns/platform/cardlang/"
    fi
fi

# TF-M's signing rules depend on the non-secure image only for their order, so a rebuild wouldn't sign it again:
# without the signed images, it does.
rm -f "$out"/ns/*signed* "$out"/ns/bin/*signed* "$out"/ns/spe/bin/*signed*

cmake -S "$here/ns" -B "$out/ns" -G Ninja \
    -DCONFIG_SPE_PATH="$out/spe/api_ns" \
    -DTFM_TESTS_PATH="$TFM_TESTS_PATH" \
    -DTFM_TOOLCHAIN_FILE="$out/spe/api_ns/cmake/toolchain_ns_GNUARM.cmake" \
    "${ns_options[@]}" \
    -DCMAKE_BUILD_TYPE="${CARDLANG_TFM_BUILD_TYPE:-Release}"
cmake --build "$out/ns"
if [ "$platform" != an521 ]; then
    check_region_defs "$out/ns"
fi
