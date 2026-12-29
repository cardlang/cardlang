#!/usr/bin/env bash
# Builds the shell on the device vault, for QEMU's MPS2 AN521, with Zephyr v4.5.1 and its TF-M 2.3.1.
#
#   ZEPHYR_WORKSPACE=<west workspace> ports/tfm/shell/build.sh <build folder>
#
# README.md says how to make the workspace. West, Zephyr's and TF-M's Python packages and dtc must be on the path, and
# ZEPHYR_TOOLCHAIN_VARIANT and ZEPHYR_SDK_INSTALL_DIR set, as for any Zephyr build. It ends with
# <build folder>/zephyr/tfm_merged.hex, both sides in one file, which starts with:
#
#   qemu-system-arm -M mps2-an521 -nographic -device loader,file=<build folder>/zephyr/tfm_merged.hex
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
: "${ZEPHYR_WORKSPACE:?set ZEPHYR_WORKSPACE to the west workspace of Zephyr}"
out=$(mkdir -p "${1:?name the build folder}" && cd "$1" && pwd)

images=$(python3 "$root/tests/tfm_applets.py" images "$out/images" "$root/examples/device-vault")

cd "$ZEPHYR_WORKSPACE"
west build -b mps2/an521/cpu0/ns -d "$out" --no-sysbuild "$here" -- -DCARDLANG_TFM_IMAGES="$images" \
    -DCARDLANG_TFM_BOOT_SESSIONS=device-vault
