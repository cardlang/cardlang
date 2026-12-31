# A shell on the device vault

A Zephyr shell in the normal world, whose commands use the device vault (`examples/device-vault/`) in the CARDLANG partition. It has the same rights as any firmware in the normal world, so what it's refused is what TF-M and the vault protect. It runs on QEMU's MPS2 AN521, with Zephyr v4.5.1 and the TF-M 2.3.1 that Zephyr brings, and on Nordic's nRF54L15, with the nRF Connect SDK ([below](#on-the-nrf54l15)).

It's under active development.

**It's a demo.** On QEMU nothing is secret, because TF-M's development settings are on: dummy keys, a fixed seed for its random generator, and MCUboot's example signing keys. On the nRF54L15, the chip makes the random numbers and the keys, but there is no secure boot and the debug port is open. So it withstands the firmware in the normal world, not someone who has the board and a debug probe.

## A first session

A new vault has to be provisioned, once. `vault lock` asks before it ends the provisioning:

```text
vault:~$ vault backend_key
The vault now knows the backend's key. Next: vault lock, which puts it in use.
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

**`backend send <text>`** plays the server: it signs a command for this device, and the vault checks it. Its private key is a published one, from the test vectors of RFC 6979. In a product, the server keeps its private key to itself, and the device has only the public key.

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

**`journal`** shows how the vault's data is stored, but never the data itself ([below](#watching-the-journal)):

| Command | What it does |
|---|---|
| `show [number]` | The sectors of the journal's region, and the last records of the log. With the number of a log sector, all of that sector's records |
| `watch on`, `watch off` | After each call to the vault, prints the records that the call wrote |
| `cut [n]` | Cuts the power in the middle of the next commit, or of the n-th |

Zephyr's own `devmem <address>` reads any address too, and `help` lists the rest.

## Watching the journal

The vault's data and its list of keys are in a storage journal in the secure side's flash (`ports/journal/README.md`). A change is first written to a log, as one or more segments. It counts from its commit on, which is a record of its own, or a mark in the segment if there is only one. A checkpoint later moves the changes to the pages, and frees the log's sectors.

Setting the backend's key makes two changes, which must happen together. This cuts the power while their commit is being written:

```text
vault:~$ journal cut
Commit 1 from now will be cut: half of its record is written, then the device restarts.
Now change something, with vault backend_key or vault counter inc 0. After the restart, see journal show.
This cut is simulated. On a board, pull the cable for a real one.
vault:~$ vault backend_key
```

After the restart, the log ends with two segments and half a commit:

```text
vault:~$ journal show
...
  at  288  segment of 4      keys, 40 bytes at 64, commits itself
  at  352  segment of 5      keys, 8 bytes at 16
  at  384  segment of 5      data, 1 byte at 1
  at  408  NOT A VALID RECORD: the log ends here
  Commit 5 is missing, so its 2 segments don't count: none of them happened.
```

The vault has no backend key, as before the command, and `vault backend_key` works when it's sent again. In a build for memory like RRAM, the start after the cut writes a stop record over the half commit, and `show` prints that.

These commands need two calls that a product must not have, so they are in the partition only with `CARDLANG_TFM_DEMO` (`ports/tfm/README.md`). Without it, they say so.

## The sources

- `src/vault_client.c`, with `src/vault_cbor.c`: the vault's client, which builds the requests, calls the partition and reads the answers. It doesn't use the shell, so firmware can use it as an example.
- `src/backend.c`: the server's side of a signed command.
- `src/journal_client.c`: the two calls about the journal.
- `src/vault_commands.c`, `backend_commands.c`, `tfm_commands.c`, `attack_commands.c` and `journal_commands.c`: the commands, and `src/shell_vault.c` what they share.
- `src/fuzz_commands.c`: malformed calls, for testing ([below](#malformed-calls)).
- `src/call_pause.c`: a pause after each call to the secure side, which one board's USB bridge needs ([below](#on-the-nrf54l15)).
- `boards/`: the settings that differ between QEMU and the nRF54L15.
- `browser/`: QEMU for WebAssembly, and what else the guide's page needs.
- `west.yml`: the workspace's manifest, with the 9 repositories of Zephyr that the build needs.

## Building

This is the build for QEMU. On Linux, with CMake, Ninja and Python 3.12 or later. Once, from the repository root, make a workspace, about 1 GB, and its toolchain, the Zephyr SDK 1.0.1:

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

The script compiles the vault too. `<build folder>/zephyr/tfm_merged.hex` has the bootloader and both sides. CMake options can follow the build folder:

| Option | What it does |
|---|---|
| `-DCARDLANG_TFM_DEMO=OFF` | Leaves out the calls behind the `journal` commands |
| `-DCARDLANG_TFM_OVERWRITE=ON` | Makes the journal's region act as RRAM and MRAM do |
| `-DCONFIG_CARDLANG_SHELL_FUZZ=y` | Adds the command `fuzz` |

## Running

```bash
qemu-system-arm -M mps2-an521 -nographic -device loader,file=<build folder>/zephyr/tfm_merged.hex
```

The Tab key completes commands. Ctrl-A, then X, ends QEMU. Its flash is RAM, so each start of QEMU is a new device, while a restart of the device keeps what is stored.

The guide's page [Attack a device vault](https://cardlang.github.io/cardlang/vault-shell/) runs the same firmware in a browser. [`browser/`](browser/README.md) builds what it needs.

## Testing

`tests/tfm_shell.py` types the commands and checks the answers. It also checks the signatures, cuts the power in several changes, and compares what `journal` shows with QEMU's flash. With the `cardlang` package installed, from the repository root:

```bash
uv run python -I tests/tfm_shell.py <build folder>
```

`--without-demo` is for a build without the demo calls, which has to refuse them. `--fuzz 5000` also sends that many malformed calls ([below](#malformed-calls)), if the build has the fuzzer. The CI workflow `.github/workflows/tfm.yml` builds the shell in three ways and runs the test on each.

The test runs on the nRF54L15 too, with the variables that [the board's instructions](../boards/nrf54l15-connectkit/README.md#writing-it-to-the-kit-and-running-the-checks) set. It **erases the chip** at the start of each part, two or three times in all. A board can't show its flash, so there the comparison is left out.

## On the nRF54L15

The board is Makerdiary's Connect Kit. With the NCS workspace and the environment of [its instructions](../boards/nrf54l15-connectkit/README.md#building-with-ncs), from the repository root:

```bash
CARDLANG_TFM_SHELL=ON ports/tfm/ncs/build.sh <build folder>
```

This compiles the vault too, and makes a demo build. CMake options can follow the build folder, such as `-DCONFIG_CARDLANG_SHELL_FUZZ=y`. The journal's region is in RRAM.

Writing it **erases the whole chip,** and the vault on it. Then restart the chip, and open its console with any serial terminal at 115200 baud. Here the console is `COM7` and the shell of the kit's own controller `COM8`:

```bash
uv run python ports/tfm/boards/nrf54l15-connectkit/new_device.py <build folder>
uv run python ports/tfm/boards/nrf54l15-connectkit/reset.py COM8
uv run python -m serial.tools.miniterm COM7 115200
```

What differs from QEMU:

- **The vault stays.** It's still there after a restart or without power, and a locked vault stays locked. Only erasing the chip makes a new one.
- **A forbidden read** ends in Zephyr's fault handler, which names the address, then restarts the chip:
  ```text
  vault:~$ attack read secure
  Reading 0x20000000. If the hardware blocks it, the device restarts.
  E: ***** SECURE FAULT *****
  E:   Address: 0x20000000
  E:   Attribution unit violation
  ```
- **The power can really fail.** Pull the cable during `vault counter run 0`. After the restart, `vault counter read 0` gives the last value shown or a few more, because the last lines are lost on their way to the PC. It never gives less.
- **Each call to the secure side takes 3 ms longer.** The kit's USB controller can lose characters that follow a pause of 1 to 3 ms in the output, so the shell makes every pause longer (`CONFIG_CARDLANG_SHELL_CALL_PAUSE_MS`). A script should send a whole line at once, not character by character.

## Malformed calls

`fuzz <first> <count>` sends the partition calls that no honest program makes: wrong types, too many vectors, lengths at the limits, addresses that the caller may not use, and commands to the vault with random bytes in them. Some go to the partition's private flash service, which has to refuse the normal world. After each call, the partition must still answer.

A call follows from its number, so `fuzz 1234 1` sends the same one again. If a call restarts the device, `fuzz <first> <count> v` finds it, because it prints each call before making it. A random command can also be a valid one and change what the vault stores.

On the nRF54L15, the fuzzer leaves out one kind of address, which restarts the chip: one where there is no memory ([why](../README.md#the-service)).
