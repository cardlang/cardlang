#!/usr/bin/env bash
# Builds TF-M with the CARDLANG partition, and the non-secure bridge, for QEMU's MPS2 AN521.
#
#   TFM_PATH=<trusted-firmware-m> TFM_TESTS_PATH=<tf-m-tests> vm/tfm/build.sh [<build folder>]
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
    -DCMAKE_BUILD_TYPE=Release \
    -DTFM_ISOLATION_LEVEL=2 \
    -DTFM_PARTITION_CRYPTO=ON \
    -DTFM_PARTITION_INTERNAL_TRUSTED_STORAGE=ON \
    -DTFM_EXTRA_MANIFEST_LIST_FILES="$here/partition/manifest_list.yaml" \
    -DTFM_EXTRA_PARTITION_PATHS="$here/partition" \
    -DCONFIG_TFM_SOURCE_PATH="$TFM_PATH"
cmake --build "$out/spe" -- install

cmake -S "$here/ns" -B "$out/ns" -G Ninja \
    -DCONFIG_SPE_PATH="$out/spe/api_ns" \
    -DTFM_TESTS_PATH="$TFM_TESTS_PATH" \
    -DTFM_TOOLCHAIN_FILE="$out/spe/api_ns/cmake/toolchain_ns_GNUARM.cmake" \
    -DCMAKE_BUILD_TYPE=Release
cmake --build "$out/ns"
