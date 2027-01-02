# The CardLang VM on Trusted Firmware-M

This port runs the CardLang VM in the secure world of a microcontroller. The secure world belongs to TrustZone-M, a feature of many Arm chips, and the software in it is Trusted Firmware-M (TF-M). TF-M is divided into *partitions*, which are kept apart from each other. The port adds one for CardLang, which holds the VM and one or more applets. The device's own firmware runs in the normal world and calls the applets through one service.

If TF-M or TrustZone is new to you, start with the guide's page [CardLang on TF-M](https://cardlang.github.io/cardlang/vault-shell/), which explains them and has a device to try in your browser. This README is for those who want to build the port, use it in firmware, or change it.

It runs on QEMU's MPS2 AN521, TF-M's reference platform, and on a real chip, Nordic's nRF54L15 ([below](#on-a-board)). The applets are built into the firmware. The reasons behind the design are in `vm/decisions.md`, from V-54 on.

## What is here

- `partition/`: the CARDLANG partition, an Application Root of Trust with one stateless service, built by TF-M as an out-of-tree partition. It runs at isolation level 2, with TF-M's IPC backend: `cardlang_partition.c`, with the applets built in (`applets.h`).
- `partition/flash/`: the CARDLANG_FLASH partition, a PSA Root of Trust, which owns the flash region of the storage journal. At level 2 an Application RoT can't reach the flash, so this partition reads, programs and erases the region for CARDLANG alone (`vm/decisions.md` V-56). On AN521 the region is 32 sectors of 4 KiB, after the platform's own areas. It tells the journal what kind of memory the region is: flash, or overwrite memory in a build that asks for it (below). Its code is `cardlang_flash.c`.
- `partition/applets.cmake`: makes the applet table from the images the build names, as constant arrays the VM reads in place, and the size of the memory they need.
- `hal/`: the HAL on TF-M (`hal_tfm.h`), described below.
- `include/cardlang_tfm.h`: the service's calls and the bridge's frames, shared by both worlds. `include/cardlang_tfm_config.h`: the TF-M options the partition needs, which are room in the internal trusted storage for every applet's persistent keys, and a smaller heap for the crypto library.
- `bridge/`: the non-secure side's bridge, `bridge.c`. It reads request frames from the UART, makes each a call to the partition, and writes back the response. Each build gives it a UART.
- `upstream/`: the build with upstream TF-M 2.3.1, for QEMU and the nRF54L15. `build.sh` builds both images. In `ns/` is the non-secure one, TF-M's bare test application (`app_broker`, from tf-m-tests) with the bridge as its thread, over the platform's CMSIS driver (`uart_cmsis.c`). `patches/` has fixes to TF-M, which `build.sh` applies to the checkout, `nrf54l15dk/` what TF-M's nRF54L15 target lacks, and `nrf54l15-connectkit/` the Connect Kit's UART pins.
- `ncs/`: the build with the nRF Connect SDK (NCS) v3.4.3, for Nordic's nRF54L15, with the crypto service on the chip's CRACEN accelerator. The non-secure image is a Zephyr application: the bridge, or the shell of `shell/`. NCS is fetched, never part of this repository, and its licence allows its use on Nordic's chips only.
- `shell/`: a demo, a command line in the normal world with which you use the device vault and attack it ([its README](shell/README.md)). It's built with Zephyr and Zephyr's own TF-M 2.3.1 for QEMU, and with NCS for the nRF54L15.
- `partition/zephyr.cmake`: adds the partitions to the TF-M that a Zephyr application builds, for `ncs/` and `shell/`.
- `boards/`: the instructions and the scripts for each board, which serve the builds in `upstream/` and `ncs/`.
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
TFM_PATH=<trusted-firmware-m> TFM_TESTS_PATH=<tf-m-tests> ports/tfm/upstream/build.sh <build folder>
```

`CARDLANG_TFM_IMAGES` names the applets built into the partition, as paths to their images separated by semicolons. Without it, the partition has none. `CARDLANG_TFM_BOOT_SESSIONS` names those whose sessions the secure side runs ([below](#the-service)), and by default there are none. The images must have no debug information, as `clc build --no-debug` makes them, and the build refuses one that has. `CARDLANG_TFM_BUILD_TYPE=MinSizeRel` makes the smallest firmware. The default is `Release`. Whatever the type, the script makes a panic in TF-M restart the device instead of halting it (`CONFIG_TFM_HALT_ON_CORE_PANIC`). On another board, keep it that way.

`CARDLANG_TFM_OVERWRITE=ON` makes the journal's region act as overwrite memory, as RRAM and MRAM are (`ports/journal/README.md` JNL-31): written in 16-byte lines, over whatever is there, and never erased. The journal then runs in its overwrite mode. AN521's flash on QEMU is RAM, and its driver writes over anything, so that mode can be checked on QEMU too, and CI runs every check in both modes. On a board, the mode follows its memory, and the flash service needs that memory's own program and read paths.

The first build downloads what TF-M's own build fetches: MCUboot, TF-PSA-Crypto, QCBOR, t_cose and CMSIS. The images end up in `<build folder>/spe/bin/bl2.axf`, which is MCUboot, and `<build folder>/ns/bin/tfm_s_ns_signed.bin`, the signed secure and non-secure images.

### The test build

`CARDLANG_TFM_TEST=ON` makes a build for the test harness. It's off by default, and a product must never have it, because it lets the normal world erase the storage, run images of its own and predict every key. It adds:

- **the test hooks** of `cl_hal_test.h`, as calls of the service: the seed of a deterministic generator, which then makes the random bytes and the keys, and a power cut at a commit;
- **images loaded at run time:** two calls take an image into a 32 KiB buffer and start it, on erased storage, in place of the applets built in. They can also start it on the storage as it is, as a firmware update would. They authenticate nothing, so they aren't a way to install applets on a device;
- **the HAL check,** which erases the storage, and calls that read the instructions and the stack used;
- **the test-only catalog** (`card.test.*`, V-33), which the corpus uses.

### The demo build

`CARDLANG_TFM_DEMO=ON` adds two calls for showing the storage journal, which the shell uses ([its README](shell/README.md)). It's off by default, a product must not have it, and it can't be on together with `CARDLANG_TFM_TEST`. The calls are:

- **what is in the journal's region:** its sectors, and the records of its log, with their places and lengths. The answer is made from those numbers alone and has no stored data. It does show when the applets store something, and how much;
- **a power cut in the middle of a commit:** half of the commit's record is written, then the device restarts. Any firmware in the normal world could use it to restart the device at a chosen commit.

### Before a product

A build without the test and demo calls isn't a product yet either. TF-M's development defaults are on: dummy provisioning, a fixed seed for its random generator, and MCUboot's example signing keys.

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

A build with `CARDLANG_TFM_BOOT_SESSIONS=device-vault` and two applets has a check that the normal world can't reset the vault's PCRs:

```bash
python3 tests/tfm_boot_session.py <build folder> examples/device-vault examples/piv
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

## On a board

[`boards/nrf54l15-connectkit/`](boards/nrf54l15-connectkit/README.md) says how to build for the nRF54L15, with upstream TF-M or with NCS, how to write it to Makerdiary's Connect Kit, and how to run the checks there.

## The service

The normal world calls the partition through one PSA service. Each call is a `psa_call` whose type names the operation (`include/cardlang_tfm.h`): install, session start and end, command, select and deselect, each for the applet its request starts with, and a security reset for all of them. `on_install`, `on_session_start` and the others run as `vm/c/include/cl_vm.h` describes.

### Calls and answers

- **The response** is the binding's: for an applet with the raw binding, the envelope of BP-53; for ISO 7816, the data and the status word (BP-51).
- **A second output,** for the test harness, gives the VM's result: its kind, category and code, such as the kind of a trap, which the envelope doesn't show.
- **A malformed call** is refused with an error, and doesn't restart the device, with the exception that the next point describes. That covers a request that is too long, an answer that doesn't fit the caller's buffer, an unknown type, and addresses the caller may not use, which TF-M checks. The shell's `fuzz` command tests it ([its README](shell/README.md#malformed-calls)).
- **The exception is an address without memory on the nRF54L15.** TF-M's port to this chip counts almost every address above the normal world's RAM as the normal world's. So an address where there is no memory passes TF-M's check, and the chip restarts when TF-M reads or writes there. The partition never sees the address, so it can't refuse the call. Nothing secure can be read or changed that way: secure addresses are refused as on QEMU. The normal world gains no new power either, since with NCS it may restart the chip at any time.
- **After each call to an applet,** the partition wipes the request and response buffers, and the HAL's memory for inputs and results.
- **The list of applets** gives each one's state: not installed, installed, or not available, because the data isn't its own or because it couldn't be loaded.

### Applets and what they store

- **Each applet** has its own VM and HAL contexts, storage and keys (HAL-5), and its SESSION, STACK and operation areas in one arena. The build makes the arena as large as the applets built in need, from their images' headers. The VM's C stack and the HAL's memory for inputs and results are shared, since one applet runs at a time.
- **Installing** gives the applet a new, zeroed partition with no keys, runs `on_install`, and then writes the applet's *install record*, in one atomic update. If the power goes before that, the applet isn't installed, and the next install starts over. An applet that is installed stays as it is, and the call fails with `PSA_ERROR_ALREADY_EXISTS`. Nothing removes an applet's data from a device.
- **At a start,** an applet with an install record is resumed: it's installed, with its data and keys, and has no session (VEX-43). The record holds a SHA-256 of the applet's name and its storage fingerprint (IMG-14). So a new version of an applet in new firmware takes over the data if it stores the same data, and otherwise it isn't available and the data stays. The name keeps one applet from taking over the data of another. It's the image's file name, so it must stay the same from one firmware to the next.
- **Storage:** the journal formats a region that holds no journal yet. Storage it can't use, such as a journal for other applets' partitions, stays as it is, and no applet starts (JNL-24).
- **A firmware update can't change the applets' storage yet.** The journal's layout covers every applet's partitions, so firmware with more or fewer applets, or with one that needs more persistent storage, finds a journal for other partitions, and no applet starts.

### Sessions

- **Sessions the secure side runs:** `CARDLANG_TFM_BOOT_SESSIONS` names applets, by their images' file names without the extension, whose sessions follow the device's starts. The partition installs such an applet at the first start and starts its session at every start, before it serves any call. The normal world can then only send it commands: installing it, starting or ending its session, and deselecting it fail with `PSA_ERROR_NOT_PERMITTED`, and a security reset leaves its session as it is. An applet whose session state records what booted needs this, such as the device vault with its PCRs, or a compromised normal world could start a new session and measure a good boot again. If installing it or starting its session fails, the applet can't be used until the next start.
- **A security reset** ends every other applet's session, and keeps what is persistent (RTF-9). The normal world asks for it with a call, and nothing restarts.

### When something fails

A fatal failure is one after which the VM can't say what was stored, for example because the flash doesn't answer. A memory error in this partition could be behind it, so the partition restarts the whole chip, through `psa_panic()`. The restart clears every volatile state there is, in this partition, in the crypto service and in the normal world, and the journal recovers at the start (JNL-22). The call never returns, so a caller must be ready to start again in the middle of one, and ask for the applets' states. A failure during the start itself doesn't restart the chip. The applets it concerns aren't available.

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

The three applets' images take 24,817 bytes more: 7,248 for the device vault, 12,760 for FIDO2 and 4,809 for PIV. Debug information would add 51,324, so the build refuses it. The whole secure image, with TF-M, its crypto service and the applets, takes 165 KB of flash and 77 KB of RAM on the nRF54L15.

| RAM of the CARDLANG partition | Bytes |
|---|---|
| The journal and its flash | 6,132 |
| The HAL's memory for inputs and results, of which 4,096 hold one result | 5,376 |
| The arena: the applets' SESSION, STACK and operation areas | 3,048 |
| Three applet slots, of 556: a VM context and a HAL context | 1,668 |
| A request and a response, of 3,080 | 6,160 |
| The C stack | 4,096 |
| **Total,** with 8 bytes of counters | **26,488** |

CARDLANG_FLASH adds 1,792, its stack included. The arena and the slots follow the applets built in. The message size, the result buffer and the C stack are settings.

**The stack:** the partition used at most 1,552 of its 4,096 bytes on QEMU, and 1,696 on the nRF54L15 with NCS, over the whole of `tests/tfm_suite.py`, which fills the stack with a pattern at the start and looks for the deepest byte changed. In a test that restarts the device, only what runs after the last restart counts. That's a test build, optimised for speed, and a measure of what the tests reach rather than a bound.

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

**Size:** NCS's secure image without the test calls takes 139 KB of flash and 71 KB of RAM.

**The split:** TF-M gives each side half of the chip's 256 KiB of RAM. Here the secure side gets 80 KiB and the normal world 176, in both builds, and the link fails if the secure side needs more. A test build keeps the half. Upstream's split is in `upstream/nrf54l15dk/include/region_defs.h`, and NCS's in the overlay in `ncs/boards/`.

## The bridge's frames

Every frame opens with the bytes `C1 1A`, so the host can skip TF-M's log on the same UART. Numbers are big-endian.

| Frame | Layout |
|---|---|
| request, host to bridge | `C1 1A`, the call's type (1 byte), the length (2 bytes), the request |
| response, bridge to host | `C1 1A`, the `psa_status_t` (4 bytes), the response's length (2 bytes), the result's length (1 byte), the response, the result |

The result is the service's second output, the VM's result, empty for calls that have none. At start, the bridge sends one response frame, with status 0 and the response `ready`. The host sees that frame in place of an answer when the device restarts during a call. A message is at most 3072 bytes, plus what a call adds to it. The profile asks for at least 1280 (BP-48), and PIV's certificates need more.
