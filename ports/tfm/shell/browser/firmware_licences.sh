#!/usr/bin/env bash
# Writes licences-firmware.txt, with the licences of what is compiled into the shell's firmware beside CardLang (README.md).
#
#   ports/tfm/shell/browser/firmware_licences.sh <output folder>
#
# With the environment that ports/tfm/shell/build.sh needs: ZEPHYR_WORKSPACE and ZEPHYR_SDK_INSTALL_DIR.
set -euo pipefail

out=${1:?name the output folder}
picolibc=$(find "$ZEPHYR_SDK_INSTALL_DIR" -name COPYING.picolibc -print -quit)
[ -n "$picolibc" ] || { echo "no licence of Picolibc in $ZEPHYR_SDK_INSTALL_DIR" >&2; exit 1; }

# licence <name> <file>...
licence() {
    printf '\n======== %s ========\n\n' "$1"
    cat "${@:2}"
}
cd "$ZEPHYR_WORKSPACE"
{
    echo "vault-shell.hex contains CardLang, under the Apache License 2.0, and the software below."
    licence "Zephyr" zephyr/LICENSE
    licence "Trusted Firmware-M" modules/tee/tf-m/trusted-firmware-m/license.rst
    licence "Mbed TLS" modules/crypto/mbedtls/LICENSE
    licence "TF-PSA-Crypto" modules/crypto/tf-psa-crypto/LICENSE
    licence "MCUboot" bootloader/mcuboot/NOTICE bootloader/mcuboot/LICENSE
    licence "CMSIS" modules/hal/cmsis_6/LICENSE
    licence "Picolibc" "$picolibc"
} > "$out/licences-firmware.txt"
