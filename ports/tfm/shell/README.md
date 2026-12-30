# A shell on the device vault

A Zephyr shell in the normal world, whose commands use the device vault (`examples/device-vault/`) in the CARDLANG partition. It has the same rights as any firmware in the normal world, so what it's refused is what TF-M and the vault protect. It runs on QEMU's MPS2 AN521, with Zephyr v4.5.1 and the TF-M 2.3.1 that Zephyr brings.

It's under active development.

**It's a demo.** TF-M's development settings are on: dummy keys, a fixed seed for its random generator, and MCUboot's example signing keys. On QEMU, nothing is secret.

## A first session

A new vault has to be provisioned, once. `vault lock` asks before it ends the provisioning:

```text
vault:~$ vault backend_key
The vault now accepts commands signed by the demo backend.
vault:~$ vault lock
This ends the provisioning for good: no new backend key and no CSR.
Type yes to lock the vault: yes
The vault is locked and in use.
```

Then seal a text, change one bit of the blob, and read the secure side's RAM:

```text
vault:~$ vault seal wifi "my password"
01000000000000b8c6afa4e3a1970813c054c0307831aed5128e30d1fc9b1b63c8deddbe264d5660ade853eb6ebe
The shell keeps this blob as wifi, in ordinary RAM. Only this vault can open it.
vault:~$ vault unseal wifi
my password
vault:~$ attack flip wifi 40
Byte 40 of a copy of wifi: ad becomes ac.
The vault refused: BadBlob.
vault:~$ attack read secure
Reading 0x38000000. If the hardware blocks it, the device restarts.
FATAL ERROR: SecureFault
```

The hardware blocks the read, TF-M reports it, and the device restarts. Afterwards the vault is still locked, with the same key and counters. The shell has lost its blobs, which were in ordinary RAM, but the vault still opens one pasted as hex: `vault unseal 0100…`.

## The commands

**`vault`** uses the vault. `csr`, `backend_key` and `lock` work before the lock, and everything from `sign` on after it.

| Command | What it does |
|---|---|
| `info`, `pubkey` | The vault's state, and the device's public key in PEM |
| `csr <name>` | A certificate signing request in PEM |
| `backend_key` | Sets the demo backend's public key in the vault |
| `lock` | Ends the provisioning, for good |
| `sign <text>` | Signs the text's SHA-256, and prints the commands that check the signature with OpenSSL |
| `attest <nonce>` | The same for a server's nonce, of 16 to 64 characters |
| `seal <name> <text> [counter] [PCRs]` | Seals a text, tied to counter 0 or another one, and to the present values of PCRs such as `0,2` |
| `unseal <name>` | Opens a blob, by its name or as hex |
| `counter read`, `inc`, `raise`, `run` | The eight counters. `run` adds 1 until Enter is pressed |
| `pcr read`, `extend` | The four PCRs. `extend` measures a text, which stands for a boot stage |

**`backend send <text>`** plays the server: it signs a command for this device, and the vault checks it. Its private key is a published one, from the test vectors of RFC 6979. In a product, the backend's private key is never on the device.

**`tfm`** uses TF-M directly: `version`, `random [count]`, and `key`, which makes a key that signs but can't be exported.

**`attack`** does what malicious firmware in the normal world could try. Each command says whether it was refused:

| Command | What it tries | What stops it |
|---|---|---|
| `read secure`, `read <address>` | Read the secure side's memory. `read ordinary` reads the shell's own, for comparison | The hardware |
| `pointer` | Have the partition read and write secure memory for the caller | TF-M checks the addresses of each call |
| `export_key` | Export the vault's keys from TF-M's crypto service by their numbers, or sign with them | TF-M gives each caller its own keys |
| `session` | Restart the vault's session, which would clear the PCRs | The secure side runs the session (`CARDLANG_TFM_BOOT_SESSIONS`) |
| `flip <blob> <byte>` | Change a bit of a sealed blob | The vault: `BadBlob` |
| `rollback <blob>` | Open a blob that an update has retired. This raises its counter, so the blob stays closed | The vault: `RolledBack` |
| `replay` | Send the backend's last command again | The vault: `Replayed` |

Zephyr's own `devmem <address>` reads any address too, and `help` lists the rest.

## The sources

- `src/vault_client.c`, with `src/vault_cbor.c`: the vault's client, which builds the requests, calls the partition and reads the answers. It doesn't use the shell, so firmware can use it as an example.
- `src/backend.c`: the server's side of a signed command.
- `src/vault_commands.c`, `backend_commands.c`, `tfm_commands.c` and `attack_commands.c`: the commands, and `src/shell_vault.c` what they share.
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
