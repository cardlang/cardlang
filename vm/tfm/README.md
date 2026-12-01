# The CardLang VM on Trusted Firmware-M

The C VM as a secure partition of Trusted Firmware-M (TF-M), on Armv8-M with TrustZone (`vm/decisions.md` V-54). The first target is QEMU's MPS2 AN521, TF-M's reference platform. For now the partition holds the HAL, not yet the VM: its service answers a ping, and runs the HAL check (`vm/c/test/hal_check.h`), so that the HAL on TF-M is compared with the host HAL before the VM moves in.

- `partition/`: the CARDLANG partition, an Application Root of Trust with one stateless service, built by TF-M as an out-of-tree partition. It runs at isolation level 2, with TF-M's IPC backend.
- `partition/flash/`: the CARDLANG_FLASH partition, a PSA Root of Trust, which owns the flash region of the storage journal. At level 2 an Application RoT can't reach the flash, so this partition reads, programs and erases the region for CARDLANG alone (`vm/decisions.md` V-56). On AN521 the region is 32 sectors of 4 KiB, after the platform's own areas.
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
TFM_PATH=<trusted-firmware-m> TFM_TESTS_PATH=<tf-m-tests> vm/tfm/build.sh <build folder>
```

The first build downloads what TF-M's own build fetches: MCUboot, TF-PSA-Crypto, QCBOR, t_cose and CMSIS. The images end up in `<build folder>/spe/bin/bl2.axf`, which is MCUboot, and `<build folder>/ns/bin/tfm_s_ns_signed.bin`, the signed secure and non-secure images.

## Running

```bash
python3 tests/tfm_hello.py <build folder>
```

It boots the images on QEMU and calls the partition through the bridge. With the C VM built for the host (`vm/c/README.md`), the HAL check compares the HAL on TF-M with the host HAL:

```bash
python3 tests/tfm_hal_check.py <build folder> --host vm/c/build/bin/hal_check
```

The CI workflow `.github/workflows/tfm.yml` builds and runs both on every change to the VM or the partition.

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
| response, bridge to host | `C1 1A`, the `psa_status_t` (4 bytes), the length (2 bytes), the response |

At start, the bridge sends one response frame, with status 0 and the payload `ready`. Requests and responses are at most 1280 bytes, the profile's limit (BP-48).
