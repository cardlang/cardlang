# The CardLang VM on Trusted Firmware-M

The C VM as a secure partition of Trusted Firmware-M (TF-M), on Armv8-M with TrustZone (`vm/decisions.md` V-54). The first target is QEMU's MPS2 AN521, TF-M's reference platform. For now the partition is a skeleton: its service answers a ping, so that the build, the manifest and the call path from the normal world are checked before the VM moves in.

- `partition/`: the CARDLANG partition, an Application Root of Trust with one stateless service, built by TF-M as an out-of-tree partition. It runs at isolation level 2, with TF-M's IPC backend.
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

It boots the images on QEMU and calls the partition through the bridge. The CI workflow `.github/workflows/tfm.yml` builds and runs it on every change to the VM or the partition.

## The bridge's frames

Every frame opens with the bytes `C1 1A`, so the host can skip TF-M's log on the same UART. Numbers are big-endian.

| Frame | Layout |
|---|---|
| request, host to bridge | `C1 1A`, the call's type (1 byte), the length (2 bytes), the request |
| response, bridge to host | `C1 1A`, the `psa_status_t` (4 bytes), the length (2 bytes), the response |

At start, the bridge sends one response frame, with status 0 and the payload `ready`. Requests and responses are at most 1280 bytes, the profile's limit (BP-48).
