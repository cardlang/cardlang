#!/usr/bin/env bash
# Builds the CARDLANG partitions with the nRF Connect SDK, v3.4.3, for the nRF54L15 on Makerdiary's Connect Kit.
#
#   NCS=<west workspace> [CARDLANG_TFM_IMAGES="<a.clvm>;<b.clvm>"] [CARDLANG_TFM_TEST=ON] ports/tfm/ncs/build.sh <build folder>
#   NCS=<west workspace> CARDLANG_TFM_SHELL=ON ports/tfm/ncs/build.sh <build folder> [<CMake option>...]
#
# The first builds the bridge, for the checks. The second builds the shell of ports/tfm/shell/ with the device vault, which
# it compiles itself, as a demo build. CMake options may follow the build folder.
#
# West, NCS's Python packages and the host tools must be on the path, and ZEPHYR_TOOLCHAIN_VARIANT and
# ZEPHYR_SDK_INSTALL_DIR set, as for any NCS build. The images are as for ports/tfm/upstream/build.sh. It ends with
# <build folder>/zephyr/tfm_merged.hex, both sides in one file. NCS is fetched, never part of this repository: its
# licence is for use on Nordic's chips only.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
: "${NCS:?set NCS to the west workspace of the nRF Connect SDK}"
out=$(mkdir -p "${1:?name the build folder}" && cd "$1" && pwd)

overlays=$here/connectkit.overlay
if [ "${CARDLANG_TFM_TEST:-OFF}" = ON ]; then
    overlays="$overlays;$here/test_build.overlay"
fi


application=$here
images=${CARDLANG_TFM_IMAGES:-}
sessions=${CARDLANG_TFM_BOOT_SESSIONS:-}
demo=OFF
if [ "${CARDLANG_TFM_SHELL:-OFF}" = ON ]; then
    root=$(cd "$here/../../.." && pwd)
    application=$(cd "$here/../shell" && pwd)
    # The memory's layout, which Zephyr finds by itself only for the application in this folder.
    overlays="$here/boards/nrf54l15dk_nrf54l15_cpuapp_ns.overlay;$overlays"
    images=$(python3 "$root/tests/tfm_applets.py" images "$out/images" "$root/examples/device-vault")
    sessions=device-vault
    demo=ON
fi

cd "$NCS"
west build -b nrf54l15dk/nrf54l15/cpuapp/ns -d "$out" --no-sysbuild "$application" -- \
    -DEXTRA_CONF_FILE="$here/tfm.conf" \
    -DEXTRA_DTC_OVERLAY_FILE="$overlays" \
    -DCARDLANG_TFM_IMAGES="$images" \
    -DCARDLANG_TFM_BOOT_SESSIONS="$sessions" \
    -DCARDLANG_TFM_TEST="${CARDLANG_TFM_TEST:-OFF}" \
    -DCARDLANG_TFM_DEMO="$demo" "${@:2}"
