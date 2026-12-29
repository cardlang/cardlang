# A shell on the device vault

A Zephyr shell in the normal world, whose commands use the device vault (`examples/device-vault/`) in the CARDLANG partition. It has the same rights as any firmware in the normal world, so what it's refused is what TF-M and the vault protect. It runs on QEMU's MPS2 AN521, with Zephyr v4.5.1 and the TF-M 2.3.1 that Zephyr brings.

It's under active development, and has one command of its own so far: `vault info` shows the vault's state. Zephyr's `devmem <address>` reads any address:

```text
vault:~$ vault info
version     device-vault 1
phase       provisioning
signatures  0
counters    8
PCRs        4
vault:~$ devmem 0x38000000
Using data width 32
FATAL ERROR: SecureFault
```

That address is in the secure side's RAM. The hardware blocks the read, TF-M reports it, and the device restarts.

The secure side installs the vault and runs its session (`CARDLANG_TFM_BOOT_SESSIONS`), so the shell can't start a new one.

**It's a demo.** TF-M's development settings are on: dummy keys, a fixed seed for its random generator, and MCUboot's example signing keys. On QEMU, nothing is secret.

- `src/vault_client.c`: the vault's client, which builds the requests, calls the partition and reads the answers. It doesn't use the shell, so firmware can use it as an example.
- `src/vault_commands.c`: the `vault` commands.
- `west.yml`: the workspace's manifest, with the 9 repositories of Zephyr that the build needs.

## Building

On Linux, with CMake, Ninja and Python 3.12 or later. Once, from the repository root, make a workspace, about 1 GB, and its toolchain, the Zephyr SDK 1.0.1:

```bash
mkdir -p <workspace>/manifest && cp ports/tfm/shell/west.yml <workspace>/manifest/ && cd <workspace>
python3 -m venv venv && . venv/bin/activate && pip install west
west init -l manifest && west update --narrow -o=--depth=1
pip install -r zephyr/scripts/requirements-base.txt ./modules/tee/tf-m/trusted-firmware-m
curl -fLO https://github.com/zephyrproject-rtos/sdk-ng/releases/download/v1.0.1/zephyr-sdk-1.0.1_linux-x86_64_minimal.tar.xz
tar -xf zephyr-sdk-1.0.1_linux-x86_64_minimal.tar.xz && (cd zephyr-sdk-1.0.1 && ./setup.sh -t arm-zephyr-eabi -h)
```

Then, from the repository root again, with `ZEPHYR_WORKSPACE` the workspace's full path:

```bash
export ZEPHYR_WORKSPACE=<workspace>
. $ZEPHYR_WORKSPACE/venv/bin/activate
export ZEPHYR_TOOLCHAIN_VARIANT=zephyr ZEPHYR_SDK_INSTALL_DIR=$ZEPHYR_WORKSPACE/zephyr-sdk-1.0.1
export PATH=$PATH:$ZEPHYR_SDK_INSTALL_DIR/hosttools/sysroots/x86_64-pokysdk-linux/usr/bin
ports/tfm/shell/build.sh <build folder>
```

The script compiles the vault too. `<build folder>/zephyr/tfm_merged.hex` has the bootloader and both sides.

## Running

```bash
qemu-system-arm -M mps2-an521 -nographic -device loader,file=<build folder>/zephyr/tfm_merged.hex
```

The Tab key completes commands. Ctrl-A, then X, ends QEMU. Its flash is RAM, so each start of QEMU is a new device, while a restart of the device keeps what is stored.
