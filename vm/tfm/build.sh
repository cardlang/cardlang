#!/usr/bin/env bash
# Builds TF-M with the CARDLANG partition, and the non-secure bridge, for QEMU's MPS2 AN521.
#
#   TFM_PATH=<trusted-firmware-m> TFM_TESTS_PATH=<tf-m-tests> [CARDLANG_TFM_IMAGES="<a.clvm>;<b.clvm>"] \
#       vm/tfm/build.sh [<build folder>]
#
# CARDLANG_TFM_IMAGES names the applets built into the partition, images from `clc build --no-debug`. CARDLANG_TFM_TEST=ON
# makes a build for the test harness, with calls that a product must not have (vm/tfm/README.md). CARDLANG_TFM_BUILD_TYPE is
# CMake's build type, Release by default; MinSizeRel makes the smallest firmware. CARDLANG_TFM_OVERWRITE=ON makes the
# journal's region act as overwrite memory, as RRAM and MRAM, written in 16-byte lines and never erased.
#
# A panic must restart the device, not halt it, because that's how the partition ends after a fatal failure. TF-M's Debug
# build type would halt, so the option is set here.
#
# Both checkouts are of TF-M 2.3.1, and Arm's GNU toolchain and TF-M's Python tools must be on the path
# (vm/tfm/README.md). The build folder defaults to vm/tfm/build. It ends with <build folder>/spe/bin/bl2.axf and
# <build folder>/ns/bin/tfm_s_ns_signed.bin, which tests/tfm_hello.py starts on QEMU.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
: "${TFM_PATH:?set TFM_PATH to a trusted-firmware-m checkout}"
: "${TFM_TESTS_PATH:?set TFM_TESTS_PATH to a tf-m-tests checkout}"
out=$(mkdir -p "${1:-$here/build}" && cd "${1:-$here/build}" && pwd)

cmake -S "$TFM_PATH" -B "$out/spe" -G Ninja \
    -DTFM_PLATFORM=arm/mps2/an521 \
    -DTFM_TOOLCHAIN_FILE="$TFM_PATH/toolchain_GNUARM.cmake" \
    -DCMAKE_BUILD_TYPE="${CARDLANG_TFM_BUILD_TYPE:-Release}" \
    -DTFM_ISOLATION_LEVEL=2 \
    -DCONFIG_TFM_HALT_ON_CORE_PANIC=OFF \
    -DTFM_PARTITION_CRYPTO=ON \
    -DTFM_PARTITION_INTERNAL_TRUSTED_STORAGE=ON \
    -DTFM_EXTRA_MANIFEST_LIST_FILES="$here/partition/manifest_list.yaml" \
    -DTFM_EXTRA_PARTITION_PATHS="$here/partition" \
    -DCARDLANG_TFM_IMAGES="${CARDLANG_TFM_IMAGES:-}" \
    -DCARDLANG_TFM_TEST="${CARDLANG_TFM_TEST:-OFF}" \
    -DCARDLANG_TFM_OVERWRITE="${CARDLANG_TFM_OVERWRITE:-OFF}" \
    -DCONFIG_TFM_SOURCE_PATH="$TFM_PATH"
cmake --build "$out/spe" -- install

# TF-M's signing rules depend on the non-secure image only for their order, so a rebuild wouldn't sign it again:
# without the signed images, it does.
rm -f "$out"/ns/*signed* "$out"/ns/bin/*signed* "$out"/ns/spe/bin/*signed*

cmake -S "$here/ns" -B "$out/ns" -G Ninja \
    -DCONFIG_SPE_PATH="$out/spe/api_ns" \
    -DTFM_TESTS_PATH="$TFM_TESTS_PATH" \
    -DTFM_TOOLCHAIN_FILE="$out/spe/api_ns/cmake/toolchain_ns_GNUARM.cmake" \
    -DCMAKE_BUILD_TYPE="${CARDLANG_TFM_BUILD_TYPE:-Release}"
cmake --build "$out/ns"
