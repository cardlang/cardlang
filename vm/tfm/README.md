# The CardLang VM on Trusted Firmware-M

The C VM as a secure partition of Trusted Firmware-M (TF-M), on Armv8-M with TrustZone (`vm/decisions.md` V-54). It runs on QEMU's MPS2 AN521, TF-M's reference platform, and on a real chip, Nordic's nRF54L15 ([below](#on-a-board-the-nrf54l15)). One partition holds several applets, built into the firmware, and the normal world calls them through one service.

- `partition/`: the CARDLANG partition, an Application Root of Trust with one stateless service, built by TF-M as an out-of-tree partition. It runs at isolation level 2, with TF-M's IPC backend: `cardlang_partition.c`, with the applets built in (`applets.h`).
- `partition/flash/`: the CARDLANG_FLASH partition, a PSA Root of Trust, which owns the flash region of the storage journal. At level 2 an Application RoT can't reach the flash, so this partition reads, programs and erases the region for CARDLANG alone (`vm/decisions.md` V-56). On AN521 the region is 32 sectors of 4 KiB, after the platform's own areas. It tells the journal what kind of memory the region is: flash, or overwrite memory in a build that asks for it (below). Its code is `cardlang_flash.c`.
- `partition/applets.cmake`: makes the applet table from the images the build names, as constant arrays the VM reads in place.
- `hal/`: the HAL on TF-M (`hal_tfm.h`), described below.
- `ns/`: the non-secure image. TF-M's bare test application (`app_broker`, from tf-m-tests) runs the bridge as its thread. The bridge, `bridge.c`, reads request frames from the UART, makes each a call to the partition, and writes back the response. Its UART is in `uart_cmsis.c`, the platform's CMSIS driver.
- `ncs/`: the same partitions in the TF-M of the nRF Connect SDK (NCS) v3.4.3, for Nordic's nRF54L15, with the crypto service on the chip's CRACEN accelerator. The non-secure image is a Zephyr application with the same bridge. NCS is fetched, never part of this repository, and its licence allows its use on Nordic's chips only.
- `include/cardlang_tfm.h`: the service's calls and the bridge's frames, shared by both worlds. `include/cardlang_tfm_config.h`: the TF-M options the partition needs, which is room in the internal trusted storage for every applet's persistent keys.
- `build.sh`: builds both images.
- `platforms/`: what TF-M's nRF54L15 target lacks, and the Connect Kit's UART pins and scripts. `patches/`: fixes to TF-M 2.3.1, which `build.sh` applies to the checkout.
- `src/cardlang/harness/tfm_bridge.py`: the host side. It starts QEMU, or restarts a board, and exchanges frames with the bridge.

## Building

On Linux, with CMake, Ninja, QEMU (`qemu-system-arm`) and Python 3.10 or later. You also need:

- **Arm's GNU toolchain** for `arm-none-eabi`, on the path. TF-M 2.3.1 refuses the `gcc-arm-none-eabi` package of Ubuntu 24.04 for a compiler bug. The CI workflow uses Arm GNU Toolchain 14.3.rel1.
- **TF-M 2.3.1 and tf-m-tests 2.3.1,** checked out side by side:
  ```bash
  git clone --depth 1 -b TF-Mv2.3.1 https://git.trustedfirmware.org/TF-M/trusted-firmware-m.git
  git clone --depth 1 -b TF-Mv2.3.1 https://git.trustedfirmware.org/TF-M/tf-m-tests.git
  ```
- **TF-M's Python tools,** in a virtual environment that is active while you build: `pip install -e trusted-firmware-m`.

Then, from the repository root:

```bash
export CARDLANG_TFM_IMAGES=$(python3 tests/tfm_applets.py images <images folder> examples/device-vault examples/piv)
TFM_PATH=<trusted-firmware-m> TFM_TESTS_PATH=<tf-m-tests> vm/tfm/build.sh <build folder>
```

`CARDLANG_TFM_IMAGES` names the applets built into the partition, as paths to their images separated by semicolons. Without it, the partition has none. The images must have no debug information, as `clc build --no-debug` makes them, and the build refuses one that has. `CARDLANG_TFM_BUILD_TYPE=MinSizeRel` makes the smallest firmware; the default is `Release`. Whatever the type, the script makes a panic in TF-M restart the device instead of halting it (`CONFIG_TFM_HALT_ON_CORE_PANIC`). On another board, keep it that way.

`CARDLANG_TFM_OVERWRITE=ON` makes the journal's region act as overwrite memory, as RRAM and MRAM are (`ports/journal/README.md` JNL-31): written in 16-byte lines, over whatever is there, and never erased. The journal then runs in its overwrite mode. AN521's flash on QEMU is RAM, and its driver writes over anything, so this is how that mode is checked on TF-M; CI runs every check in both modes. On a board, the mode follows its memory, and the flash service needs that memory's own program and read paths.

### The test build

`CARDLANG_TFM_TEST=ON` makes a build for the test harness. It's off by default, and a product must never have it, because it lets the normal world erase the storage, run images of its own and predict every key. It adds:

- **the test hooks** of `cl_hal_test.h`, as calls of the service: the seed of a deterministic generator, which then makes the random bytes and the keys, and a power cut at a commit;
- **images loaded at run time:** two calls take an image into a 32 KiB buffer and start it, on erased storage, in place of the applets built in. They can also start it on the storage as it is, as a firmware update would. They authenticate nothing, so they aren't a way to install applets on a device;
- **the HAL check,** which erases the storage, and calls that read the instructions and the stack used;
- **the test-only catalog** (`card.test.*`, V-33), which the corpus uses.

The build without it isn't a product yet either. TF-M's development defaults are on: dummy provisioning, a fixed seed for its random generator, and MCUboot's example signing keys.

The first build downloads what TF-M's own build fetches: MCUboot, TF-PSA-Crypto, QCBOR, t_cose and CMSIS. The images end up in `<build folder>/spe/bin/bl2.axf`, which is MCUboot, and `<build folder>/ns/bin/tfm_s_ns_signed.bin`, the signed secure and non-secure images.

## Running

```bash
python3 tests/tfm_hello.py <build folder>
```

It boots the images on QEMU and calls the partition through the bridge. A build without the test calls has a check of its own, with the same projects as its applets. It starts from blank flash, and checks that the test calls are refused, that the applets' scenarios pass, that a journal for other partitions isn't used, and that keys don't come from the test generator:

```bash
python3 tests/tfm_production.py <build folder> examples/device-vault examples/piv
```

Both builds have the check of restarts, again with the same projects, the device vault first. It resets the machine, and checks that installed applets are still installed, with their data and keys. On a test build it also cuts the power at every commit of an install, and checks what a fatal failure leaves:

```bash
python3 tests/tfm_restart.py <build folder> examples/device-vault examples/piv
```

The other checks need a test build. With the C VM built for the host (`ports/host/README.md`), the HAL check compares the HAL on TF-M with the host HAL:

```bash
python3 tests/tfm_hal_check.py <build folder> --host ports/host/build/bin/hal_check
```

The applets' scenarios run in the partition too:

```bash
python3 tests/tfm_applets.py run <build folder> examples/device-vault examples/piv
```

**The harness's tests** run on the backend `tfm` (`src/cardlang/harness/README.md`), which loads each program's image into the partition's RAM, so one firmware serves every test. With the `cardlang` package installed:

```bash
CARDLANG_TFM_BUILD=<build folder> uv run python -I tests/tfm_suite.py
```

It runs the scenario corpus, the device vault's, FIDO2's and PIV's own checks, and the example scenarios, up to 8 at a time (`--jobs`), each on QEMUs of its own. One of them runs alone with, for example, `uv run python -I examples/piv/check.py . --backend tfm`.

The CI workflow `.github/workflows/tfm.yml` makes both builds, with the device vault, FIDO2 and PIV, and runs all of these on every change to the VM, the partition, the compiler, the examples or the corpus.

## On a board: the nRF54L15

The partition runs on Nordic's nRF54L15, a Cortex-M33 with 256 KB of RAM and 1.5 MB of RRAM. The board is Makerdiary's **nRF54L15 Connect Kit.** There are two builds, with the same partition, HAL and applets:

| | Upstream TF-M | The nRF Connect SDK (NCS) |
|---|---|---|
| Crypto | TF-M's software | The chip's CRACEN accelerator |
| Non-secure side | TF-M's test application | A Zephyr application (`ncs/`) |
| Build script | `build.sh` | `ncs/build.sh` |

Neither has secure boot, so nothing checks the firmware at a start, and the debug port is open. Neither is a product. CI doesn't use the board, or build for NCS.

### Building with upstream TF-M

As [above](#building), with the platform named:

```bash
export CARDLANG_TFM_IMAGES=$(python3 tests/tfm_applets.py images <images folder> examples/device-vault examples/fido2 examples/piv)
CARDLANG_TFM_PLATFORM=nrf54l15-connectkit CARDLANG_TFM_TEST=ON \
    TFM_PATH=<trusted-firmware-m> TFM_TESTS_PATH=<tf-m-tests> vm/tfm/build.sh <build folder>
```

`nrf54l15` instead builds for Nordic's own nRF54L15-DK, which hasn't been tried on that board.

### Building with NCS

NCS is a workspace of repositories, and `ncs/west.yml` names those this build needs, about 1 GB of them. **NCS has a licence of its own, for use on Nordic's chips only.** That's why it's fetched, and no part of it is in this repository.

Once, on Linux, make the workspace and its toolchain, the Zephyr SDK 1.0.1:

```bash
mkdir -p ncs/manifest && cp vm/tfm/ncs/west.yml ncs/manifest/ && cd ncs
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
CARDLANG_TFM_TEST=ON vm/tfm/ncs/build.sh <build folder>
```

The firmware is `<build folder>/zephyr/tfm_merged.hex`, both sides in one file. At its first start, NCS writes random filler to two reserved slots of the chip's key store (KMU).

### Writing it to the kit, and the checks

The kit's debug probe is CMSIS-DAP, which [pyOCD](https://pyocd.io) drives: `uv tool install pyocd` (0.47 was used). The kit has two serial ports. The first is the chip's console, and the second the shell of the kit's own controller, which restarts the chip.

This **erases the whole chip,** keys and storage included, then writes a build of either kind:

```bash
uv run python vm/tfm/platforms/nrf54l15-connectkit/new_device.py <build folder>
```

It erases first because pyOCD can't write to the chip while TF-M is on it. It also leaves the chip stopped, and the checks start it.

The checks are those of QEMU, told where the board is. For a test build, with the console on `COM7` and the shell on `COM8`:

```bash
python=$PWD/.venv/bin/python                                  # on Windows: C:/<path>/.venv/Scripts/python.exe
export CARDLANG_TFM_PORT=COM7
export CARDLANG_TFM_RESET="$python vm/tfm/platforms/nrf54l15-connectkit/reset.py COM8"
export CARDLANG_TFM_NEW_DEVICE="$python vm/tfm/platforms/nrf54l15-connectkit/new_device.py"

$python tests/tfm_hello.py <build folder>
$python tests/tfm_applets.py run <build folder> examples/device-vault examples/fido2 examples/piv
$python -I tests/tfm_suite.py --jobs 1
```

Two things differ from QEMU:

- **The board keeps its storage** from one check to the next, where each start of QEMU is a new device. `tfm_restart.py` and `tfm_production.py` need a new device at each start, so they run `CARDLANG_TFM_NEW_DEVICE` themselves, and **erase the chip each time.**
- **A board is one card at a time.** The suite can't run its tests side by side, and a program that starts a second card can't use the first again.

`src/cardlang/harness/tfm_bridge.py` describes these variables, for another board.

## The service

Each call is a `psa_call` whose type names the operation (`include/cardlang_tfm.h`): install, session start and end, command, select and deselect, each for the applet its request starts with, and a security reset for all of them. `on_install`, `on_session_start` and the others run as `vm/c/include/cl_vm.h` describes.

- **The response** is the binding's: for an applet with the raw binding, the envelope of BP-53; for ISO 7816, the data and the status word (BP-51).
- **A second output,** for the test harness, gives the VM's result: its kind, category and code, such as the kind of a trap, which the envelope doesn't show.
- **Each applet** has its own VM and HAL contexts, storage and keys (HAL-5), and its SESSION, STACK and operation areas in one arena of 16 KiB. The VM's C stack is the partition's, since one applet runs at a time.
- **Installing** gives the applet a new, zeroed partition with no keys, runs `on_install`, and then writes the applet's *install record*, in one atomic update. If the power goes before that, the applet isn't installed, and the next install starts over. An applet that is installed stays as it is, and the call fails with `PSA_ERROR_ALREADY_EXISTS`. Nothing removes an applet's data from a device.
- **At a start,** an applet with an install record is resumed: it's installed, with its data and keys, and has no session (VEX-43). The record holds a SHA-256 of the applet's name and its storage fingerprint (IMG-14). So a new version of an applet in new firmware takes over the data if it stores the same data, and otherwise it isn't available and the data stays. The name keeps one applet from taking over the data of another. It's the image's file name, so it must stay the same from one firmware to the next.
- **A security reset** ends every applet's session, and keeps what is persistent (RTF-9). The normal world asks for it with a call, and nothing restarts.
- **A fatal failure restarts the whole chip,** through `psa_panic()`. It's one after which the VM can't say what was stored, such as a flash that doesn't answer, and a memory error in this partition could be behind it. The restart clears every volatile state there is, in this partition, in the crypto service and in the normal world, and the journal recovers at the start (JNL-22). The call never returns, so a caller must be ready to start again in the middle of one, and ask for the applets' states. A failure during the start itself doesn't restart the chip. The applets it concerns aren't available.
- **After each call to an applet,** the partition wipes the request and response buffers, and the HAL's memory for inputs and results.
- **The list of applets** gives each one's state: not installed, installed, or not available, because the data isn't its own or because it couldn't be loaded.
- **A firmware update can't change the applets' storage yet.** The journal's layout covers every applet's partitions, so firmware with more or fewer applets, or with one that needs more persistent storage, finds a journal for other partitions, and no applet starts.
- **Storage:** the journal formats a region that holds no journal yet. Storage it can't use, such as a journal for other applets' partitions, stays as it is, and no applet starts (JNL-24).

## The HAL

The HAL of `vm/hal.md`, for the applications in the partition:

- **Storage:** the storage journal (`ports/journal/README.md`) on CARDLANG_FLASH's region, in the mode of its memory: flash, or overwrite memory. Each application has two journal partitions: its data, and its key map followed by its install record. The record is a state byte, 7 reserved bytes and the 32 bytes that say what is installed.
- **Keys:** PSA keys of TF-M's crypto service, whose material never enters the partition. Persistent keys are PSA persistent keys, in a range of identifiers for each application, named by the key map (JNL-26), so that they join transactions. An imported P-256 key is checked here, since not every crypto service does it: a public key is on the curve, and a private one in range; volatile and command keys are PSA volatile keys. Each key's policy allows every use the profile makes of its type: an AES key serves CBC and GCM, and a P-256 private key ECDSA and ECDH, through PSA's enrollment algorithm.
- **Cryptography and randomness:** the crypto service, through the PSA Crypto API. Inputs go to it in chunks, so their size isn't bounded by its buffers.
- **The test hooks,** in a test build: the host HAL's deterministic generator, which then also makes every key the HAL generates, so that the two HALs compute the same results, and the power cut at a commit.

`tests/tfm_hal_check.py` runs the HAL check in the partition, through the bridge, and compares its report with the host HAL's, section by section.

Its files follow the host HAL's (`ports/host/README.md`), and share `tfm_internal.h`: `tfm_store.c` has the store, its flash through CARDLANG_FLASH and the install record, `tfm_storage.c` storage, `tfm_keys.c` the key map and the keys, `tfm_crypto.c` inputs, results and one-shot cryptography, `tfm_operations.c` multi-part cryptography, and `tfm_random.c` randomness and the test hooks.

## Figures

Measured on 2026-12-06 for Cortex-M33, with Arm GNU Toolchain 14.3.rel1, the device vault, FIDO2 and PIV, and no test calls, optimised for size (`MinSizeRel`). Code is each object file's, with its constants, before linking.

| Code | Bytes |
|---|---|
| The VM: interpreter and native library | 15,531 |
| The storage journal | 10,138 |
| The HAL on TF-M | 6,426 |
| The partition's service | 1,865 |
| CARDLANG_FLASH | 420 |
| **Total** | **34,380** |

The three applets' images take 24,817 bytes more: 7,248 for the device vault, 12,760 for FIDO2 and 4,809 for PIV. Debug information would add 51,324, which is why the build refuses it. The whole secure image, with TF-M, its crypto service and the applets, takes 165 KB of flash and 110 KB of RAM.

| RAM of the CARDLANG partition | Bytes |
|---|---|
| Four applet slots, of 5,928: a VM context (252), a HAL context (5,668, of which 4,096 hold one result) | 23,712 |
| The arena: the applets' SESSION, STACK and operation areas | 16,384 |
| The journal and its flash | 6,132 |
| A request and a response, of 3,080 | 6,160 |
| The C stack | 8,192 |
| **Total,** with 8 bytes of counters | **60,588** |

CARDLANG_FLASH adds 1,792, its stack included. These are choices, not needs: the slots, the arena, the message size and the result buffer are settings, and the three applets use 3,076 bytes of the arena.

**The stack:** the partition used at most 1,560 of its 8,192 bytes, over the whole of `tests/tfm_suite.py`, which fills the stack with a pattern at the start and looks for the deepest byte changed. In a test that restarts the device, only what runs after the last restart counts. That's a test build, optimised for speed, and a measure of what the tests reach rather than a bound.

### Speed on the nRF54L15

Measured on 2026-12-22 on the Connect Kit, by an applet that repeats each call, on test builds optimised for size, both at 128 MHz. A call's time is what an applet waits for: the VM, the HAL and the calls to the crypto service count, and the serial line doesn't.

| Call | Upstream TF-M, software | NCS, CRACEN |
|---|---|---|
| ECDSA P-256, sign | 189.5 ms | 1.85 ms |
| ECDSA P-256, verify | 546.4 ms | 2.84 ms |
| ECDH P-256 | 172.0 ms | 1.42 ms |
| AES-256-GCM, 1 KiB | 12.06 ms | 1.13 ms |
| AES-256-CBC, 1 KiB | 1.88 ms | 0.91 ms |
| SHA-256, 1 KiB | 1.03 ms | 0.53 ms |
| HKDF-SHA-256, 32 bytes | 0.93 ms | 0.80 ms |
| HMAC-SHA-256, 32 bytes | 0.53 ms | 0.46 ms |
| SHA-256, 32 bytes | 0.34 ms | 0.34 ms |

A call on a few bytes gains little or nothing. The chip's own random numbers and key generation weren't measured, since a test build has the test generator instead.

These are whole commands of the examples, within a few milliseconds. Here upstream's build is optimised for speed:

| Command | Upstream TF-M, software | NCS, CRACEN |
|---|---|---|
| FIDO2 makeCredential | 387 ms | 34 ms |
| FIDO2 getAssertion | 555 ms | 28 ms |
| PIV, a signature or a key agreement | 177 to 194 ms | 7 to 9 ms |
| The device vault, checking a signed command | 552 ms | 10 ms |

Commands without P-256 take up to a few milliseconds more on NCS, and some that write storage 20 to 30 ms more.

**Size:** NCS's secure image without the test calls takes 139 KB of flash and 105 KB of RAM.

## The bridge's frames

Every frame opens with the bytes `C1 1A`, so the host can skip TF-M's log on the same UART. Numbers are big-endian.

| Frame | Layout |
|---|---|
| request, host to bridge | `C1 1A`, the call's type (1 byte), the length (2 bytes), the request |
| response, bridge to host | `C1 1A`, the `psa_status_t` (4 bytes), the response's length (2 bytes), the result's length (1 byte), the response, the result |

The result is the service's second output, the VM's result, empty for calls that have none. At start, the bridge sends one response frame, with status 0 and the response `ready`. The host sees that frame in place of an answer when the device restarts during a call. A message is at most 3072 bytes, plus what a call adds to it. The profile asks for at least 1280 (BP-48), and PIV's certificates need more.
