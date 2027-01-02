# CardLang on Makerdiary's nRF54L15 Connect Kit

How to build the [TF-M port](../../README.md) for Nordic's nRF54L15, write it to this board and run the checks on it. The nRF54L15 is a microcontroller with TrustZone-M, a Cortex-M33 processor, 256 KB of RAM and 1.5 MB of RRAM. If you'd like something to try by hand, build the shell on the device vault, which has [its own instructions](../../shell/README.md#on-the-nrf54l15).

You can build the port in two ways, with the same CARDLANG partition, HAL and applets:

| | Upstream TF-M | The nRF Connect SDK (NCS) |
|---|---|---|
| Crypto | TF-M's software | The chip's CRACEN accelerator |
| Non-secure side | TF-M's test application | A Zephyr application |
| Build script | `ports/tfm/upstream/build.sh` | `ports/tfm/ncs/build.sh` |

Neither has secure boot, so nothing checks the firmware at a start, and the debug port is open. Neither is a product. CI doesn't use the board, or build for NCS.

## Building with upstream TF-M

As for [QEMU](../../README.md#building), with the platform named:

```bash
export CARDLANG_TFM_IMAGES=$(python3 tests/tfm_applets.py images <images folder> examples/device-vault examples/fido2 examples/piv)
CARDLANG_TFM_PLATFORM=nrf54l15-connectkit CARDLANG_TFM_TEST=ON \
    TFM_PATH=<trusted-firmware-m> TFM_TESTS_PATH=<tf-m-tests> ports/tfm/upstream/build.sh <build folder>
```

`nrf54l15` instead builds for Nordic's own nRF54L15-DK, which hasn't been tried on that board.

## Building with NCS

NCS is a workspace of repositories, and `ports/tfm/ncs/west.yml` names those this build needs, about 1 GB of them. **NCS has a licence of its own, for use on Nordic's chips only.** That's why it's fetched, and no part of it is in this repository.

Once, on Linux, make the workspace and its toolchain, the Zephyr SDK 1.0.1:

```bash
mkdir -p ncs/manifest && cp ports/tfm/ncs/west.yml ncs/manifest/ && cd ncs
python3 -m venv venv && . venv/bin/activate && pip install west==1.4.0
west init -l manifest && west update --narrow -o=--depth=1
pip install -r zephyr/scripts/requirements-base.txt -r nrf/scripts/requirements-base.txt -r nrf/scripts/requirements-build.txt
curl -fLO https://github.com/zephyrproject-rtos/sdk-ng/releases/download/v1.0.1/zephyr-sdk-1.0.1_linux-x86_64_minimal.tar.xz
tar -xf zephyr-sdk-1.0.1_linux-x86_64_minimal.tar.xz && (cd zephyr-sdk-1.0.1 && ./setup.sh -t arm-zephyr-eabi -h)
```

Then, from the repository root, with `NCS` the workspace's full path:

```bash
export NCS=<workspace>
. $NCS/venv/bin/activate
export ZEPHYR_TOOLCHAIN_VARIANT=zephyr ZEPHYR_SDK_INSTALL_DIR=$NCS/zephyr-sdk-1.0.1
export PATH=$PATH:$ZEPHYR_SDK_INSTALL_DIR/hosttools/sysroots/x86_64-pokysdk-linux/usr/bin
export CARDLANG_TFM_IMAGES=$(python3 tests/tfm_applets.py images <images folder> examples/device-vault examples/fido2 examples/piv)
CARDLANG_TFM_TEST=ON ports/tfm/ncs/build.sh <build folder>
```

The firmware is `<build folder>/zephyr/tfm_merged.hex`, both sides in one file. At its first start, NCS writes random filler to two reserved slots of the chip's key store (KMU).

## Writing it to the kit, and running the checks

The kit's debug probe is CMSIS-DAP, which [pyOCD](https://pyocd.io) drives: `uv tool install pyocd` (0.47 was used). The kit has two serial ports. The first is the chip's console, and the second the shell of the kit's own controller, which restarts the chip.

This **erases the whole chip,** keys and storage included, then writes a build of either kind:

```bash
uv run python ports/tfm/boards/nrf54l15-connectkit/new_device.py <build folder>
```

It erases first because pyOCD can't write to the chip while TF-M is on it. It also leaves the chip stopped, and the checks start it.

The checks are the same as on QEMU. Environment variables tell them where the board is. For a test build, with the console on `COM7` and the shell on `COM8`:

```bash
python=$PWD/.venv/bin/python                                  # on Windows: C:/<path>/.venv/Scripts/python.exe
export CARDLANG_TFM_PORT=COM7
export CARDLANG_TFM_RESET="$python ports/tfm/boards/nrf54l15-connectkit/reset.py COM8"
export CARDLANG_TFM_NEW_DEVICE="$python ports/tfm/boards/nrf54l15-connectkit/new_device.py"

$python tests/tfm_hello.py <build folder>
$python tests/tfm_applets.py run <build folder> examples/device-vault examples/fido2 examples/piv
$python -I tests/tfm_suite.py --jobs 1
```

Two things differ from QEMU:

- **The board keeps its storage** from one check to the next, where each start of QEMU is a new device. `tfm_restart.py` and `tfm_production.py` need a new device at each start, so they run `CARDLANG_TFM_NEW_DEVICE` themselves, and **erase the chip each time.**
- **A board is one card at a time.** The suite can't run its tests side by side, and a program that starts a second card can't use the first again.

`src/cardlang/harness/tfm_bridge.py` describes these variables, for another board.

The speed and the size on this chip are among the [figures](../../README.md#speed-on-the-nrf54l15) of the port.
