# The CardLang VM on Trusted Firmware-M

The C VM as a secure partition of Trusted Firmware-M (TF-M), on Armv8-M with TrustZone (`vm/decisions.md` V-54). The first target is QEMU's MPS2 AN521, TF-M's reference platform. One partition holds several applets, built into the firmware, and the normal world calls them through one service.

- `partition/`: the CARDLANG partition, an Application Root of Trust with one stateless service, built by TF-M as an out-of-tree partition. It runs at isolation level 2, with TF-M's IPC backend.
- `partition/flash/`: the CARDLANG_FLASH partition, a PSA Root of Trust, which owns the flash region of the storage journal. At level 2 an Application RoT can't reach the flash, so this partition reads, programs and erases the region for CARDLANG alone (`vm/decisions.md` V-56). On AN521 the region is 32 sectors of 4 KiB, after the platform's own areas.
- `partition/applets.cmake`: makes the applet table from the images the build names, as constant arrays the VM reads in place.
- `hal/`: the HAL on TF-M (`hal_tfm.h`), described below.
- `ns/`: the non-secure image. TF-M's bare test application (`app_broker`, from tf-m-tests) runs the bridge as its thread. The bridge reads request frames from the UART, makes each a call to the partition, and writes back the response.
- `include/cardlang_tfm.h`: the service's calls and the bridge's frames, shared by both worlds.
- `build.sh`: builds both images.
- `src/cardlang/harness/tfm_bridge.py`: the host side. It starts QEMU and exchanges frames with the bridge.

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

`CARDLANG_TFM_IMAGES` names the applets built into the partition, as paths to their images separated by semicolons. Without it, the partition has none.

The first build downloads what TF-M's own build fetches: MCUboot, TF-PSA-Crypto, QCBOR, t_cose and CMSIS. The images end up in `<build folder>/spe/bin/bl2.axf`, which is MCUboot, and `<build folder>/ns/bin/tfm_s_ns_signed.bin`, the signed secure and non-secure images.

## Running

```bash
python3 tests/tfm_hello.py <build folder>
```

It boots the images on QEMU and calls the partition through the bridge. With the C VM built for the host (`vm/c/README.md`), the HAL check compares the HAL on TF-M with the host HAL:

```bash
python3 tests/tfm_hal_check.py <build folder> --host vm/c/build/bin/hal_check
```

The applets' scenarios run in the partition too:

```bash
python3 tests/tfm_applets.py run <build folder> examples/device-vault examples/piv
```

**The harness's tests** run on the backend `tfm` (`src/cardlang/harness/README.md`), which loads each program's image into the partition's RAM, so one firmware serves every test. With the `cardlang` package installed:

```bash
CARDLANG_TFM_BUILD=<build folder> uv run python -I tests/tfm_suite.py
```

It runs the scenario corpus, the device vault's, FIDO2's and PIV's own checks, and the example scenarios. One of them runs alone with, for example, `uv run python -I examples/piv/check.py . --backend tfm`.

The CI workflow `.github/workflows/tfm.yml` builds the firmware with the device vault, FIDO2 and PIV, and runs all of these on every change to the VM, the partition, the compiler, the examples or the corpus.

## The service

Each call is a `psa_call` whose type names the operation (`include/cardlang_tfm.h`): install, session start and end, security reset, command, select and deselect, each for the applet its request starts with. `on_install`, `on_session_start` and the others run as `vm/c/include/cl_vm.h` describes.

- **The response** is the binding's: for an applet with the raw binding, the envelope of BP-53; for ISO 7816, the data and the status word (BP-51).
- **A second output,** for the test harness, gives the VM's result: its kind, category and code, such as the kind of a trap, which the envelope doesn't show.
- **Each applet** has its own VM and HAL contexts, storage and keys (HAL-5), and its SESSION, STACK and operation areas in one arena of 16 KiB. The VM's C stack is the partition's, since one applet runs at a time.
- **Installing** gives the applet a new, zeroed partition with no keys, and runs `on_install`. An applet stays installed while the firmware runs. After a restart, nothing yet tells the VM that an applet was installed before: the VM has no entry that resumes one without running `on_install` again. On QEMU this doesn't show, since its flash doesn't survive a restart either.
- **In a test build,** which this is, storage the journal can't open is erased and formatted, since QEMU's new memory isn't erased flash; the test hooks (`cl_hal_test.h`) are calls of the service; the test-only catalog is there; and two calls load an image into RAM and start it, on new storage, in place of the applets built in. Installing applets on a device is another matter: these calls check nothing about who sends the image, and a product must not have them.

## The HAL

The HAL of `vm/hal.md`, for the applications in the partition:

- **Storage:** the storage journal (`vm/journal.md`) on CARDLANG_FLASH's region. Each application has two journal partitions, its data and its key map.
- **Keys:** PSA keys of TF-M's crypto service, whose material never enters the partition. Persistent keys are PSA persistent keys, in a range of identifiers for each application, named by the key map (JNL-26), so that they join transactions; volatile and command keys are PSA volatile keys. Each key's policy allows every use the profile makes of its type: an AES key serves CBC and GCM, and a P-256 private key ECDSA and ECDH, through PSA's enrollment algorithm.
- **Cryptography and randomness:** the crypto service, through the PSA Crypto API. Inputs go to it in chunks, so their size isn't bounded by its buffers.
- **The test hooks,** in this build: the host HAL's deterministic generator, which then also makes every key the HAL generates, so that the two HALs compute the same results, and the power cut at a commit.

`tests/tfm_hal_check.py` runs the HAL check in the partition, through the bridge, and compares its report with the host HAL's, section by section.

## The bridge's frames

Every frame opens with the bytes `C1 1A`, so the host can skip TF-M's log on the same UART. Numbers are big-endian.

| Frame | Layout |
|---|---|
| request, host to bridge | `C1 1A`, the call's type (1 byte), the length (2 bytes), the request |
| response, bridge to host | `C1 1A`, the `psa_status_t` (4 bytes), the response's length (2 bytes), the result's length (1 byte), the response, the result |

The result is the service's second output, the VM's result, empty for calls that have none. At start, the bridge sends one response frame, with status 0 and the response `ready`. A message is at most 3072 bytes, plus what a call adds to it. The profile asks for at least 1280 (BP-48), and PIV's certificates need more.
