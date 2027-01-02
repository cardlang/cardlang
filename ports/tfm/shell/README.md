# A shell on the device vault

This is a demo of CardLang in Trusted Firmware-M (TF-M), to be used by hand. TF-M is the software in the secure world of Arm microcontrollers with TrustZone-M. Here it holds the CardLang VM, which runs the [device vault](../../../examples/device-vault/README.md), an applet that keeps the device's keys. The normal world has a command line, Zephyr's shell, with commands that use the vault and commands that attack it.

The shell has the same rights as any other firmware in the normal world. So when it's refused something, malware in a device's firmware would be refused it too.

You can try it without building anything on the guide's page [CardLang on TF-M](https://cardlang.github.io/cardlang/vault-shell/), which also explains the ideas behind it. This README is the reference: all the commands, how to build the shell, and how to run and test it. It runs in QEMU, which emulates Arm's MPS2 AN521 board, and on Nordic's nRF54L15 ([below](#on-the-nrf54l15)).

**It's a demo, not a product.** On QEMU nothing is secret, because TF-M uses its development settings: dummy keys, a random generator with a fixed seed, and MCUboot's example signing keys. The nRF54L15 makes its own keys and random numbers, but there's no secure boot and the debug port is open. That protects the vault from the firmware in the normal world, but not from someone who has the board and a debug probe.

## A first session

A new vault first has to be provisioned, which a manufacturer would do in the factory. It gets the public key of the server whose commands it will check, and is then locked:

```text
vault:~$ vault backend_key
The vault now has the server's public key, to check its commands with. Next: vault lock.
vault:~$ vault lock
This ends the provisioning for good. The vault can then be used, but the server's key can't
be changed any more.
Type yes to lock the vault: yes
The vault is locked. It now signs, seals data and checks the server's commands.
```

Now the vault can seal a secret. It wraps it with a key of its own, using AES-256-GCM, so that only this vault can open it. The result is called a *blob*. The attack changes one bit of it:

```text
vault:~$ vault seal wifi "my password"
010000000000009705d312d7053e5c5d3d8a8661b310b3665449ab722c92a961adbdf3f76598b2e77f9b1e6fa42d
That's the wrapped text, called a blob. Only this vault can open it.
It has the value of counter 0 in it, which is 0 now. The shell keeps it as wifi.
vault:~$ vault unseal wifi
my password
vault:~$ attack flip wifi 40
The attacker changes one bit in a copy of wifi: byte 40 was 7f, and is now 7e.
The vault refused: BadBlob.
This vault didn't seal these bytes, or they have changed since.
```

Another attack reads the secure world's memory directly:

```text
vault:~$ attack read secure
Reading address 0x38000000, in the secure world's memory.
If the hardware blocks the read, the device restarts.
FATAL ERROR: SecureFault
```

The hardware blocks the read, and TF-M restarts the device. The vault is still locked afterwards, with the same key and counters. The shell has lost its blobs, because it keeps them in ordinary RAM. If you've copied one, the vault still opens it: `vault unseal 0100…`.

## The commands

**`vault`** uses the vault. `csr`, `backend_key` and `lock` work before the lock, and everything from `sign` on after it.

| Command | What it does |
|---|---|
| `info`, `pubkey` | The vault's phase and how much it has, and the device's public key in PEM |
| `csr <name>` | A certificate signing request in PEM |
| `backend_key` | Gives the vault the server's public key |
| `lock` | Ends the provisioning for good. It asks first |
| `sign <text>` | Signs the text's SHA-256, and prints the commands that check the signature with OpenSSL |
| `attest <nonce>` | The same for a server's nonce, of 16 to 64 characters |
| `seal <name> <text> [counter] [PCRs]` | Wraps a text with the vault's own key. The blob also has the current value of counter 0 or another one in it, and the vault refuses to open it once that counter is higher. With PCRs such as `0,2`, it opens only while they have their present values |
| `unseal <name>` | Has the vault unwrap a blob, given by its name or as hex |
| `counter read`, `inc`, `raise`, `run` | The eight counters, which only go up. `run` adds 1 until Enter is pressed |
| `pcr read`, `extend` | The four PCRs, registers that record what booted. `extend` adds a text to the record, in place of a piece of boot software |

**`backend send <text>`** plays the *backend*, the server that sends the device its commands. It signs a command for this device, and the vault checks it. Its private key is a published one, from the test vectors of RFC 6979. In a product, only the server has the private key, and the device has the public key.

**`tfm`** uses TF-M directly, without the vault: `version`, `random [count]`, and `key`, which makes a key that signs but can't be exported.

**`attack`** does what malicious firmware in the normal world could try. Each command says whether it was refused:

| Command | What it tries | What stops it |
|---|---|---|
| `read secure`, `read <address>` | Read the secure world's memory. `read ordinary` reads the shell's own, for comparison | The hardware |
| `pointer` | Call the secure world with an address in its own memory, as the place of the request or of the answer, so that it copies a secret out or overwrites something | TF-M checks that the caller itself may use the addresses |
| `export_key` | Export the vault's keys from TF-M's crypto service by their numbers, or sign with them | TF-M gives each caller its own keys |
| `session` | Restart the vault's session, which would clear the PCRs | Only the secure world may start the session (`CARDLANG_TFM_BOOT_SESSIONS`) |
| `flip <blob> <byte>` | Change a bit of a sealed blob | The vault: `BadBlob` |
| `rollback <blob>` | Bring back an old blob. The command first raises the blob's counter, as the firmware would before it seals something newer, and then has the vault open the blob. The counter stays raised, so the blob can't be opened any more | The vault: `RolledBack` |
| `replay` | Send the server's last command again | The vault: `Replayed` |

**`journal`** shows how the vault's data is stored, but never the data itself ([below](#watching-the-journal)):

| Command | What it does |
|---|---|
| `show [number]` | The sectors of the journal's region, and the last records of the log. With the number of a log sector, all of that sector's records |
| `watch on`, `watch off` | After each call to the vault, prints the records that the call wrote |
| `cut [n]` | Simulates a power cut in the middle of the next commit, or of the n-th |

Zephyr's own `devmem <address>` reads any address too, and `help` lists the rest.

## Watching the journal

The vault's data must survive a power cut at any moment. For that, it's kept in a [storage journal](../../journal/README.md), in flash memory that only the secure world can reach. The journal writes each change to a log first, as one or more *segments*. The change counts only once its *commit* is written too, which is a record of its own, or a mark in the segment if there is only one. From time to time, a *checkpoint* moves the changes from the log to the pages, where the data has its permanent place, and frees the log's sectors.

The `journal` commands show this at work. `vault backend_key`, for example, makes two changes that must happen together. Here the power fails while their commit is being written:

```text
vault:~$ journal cut
The power will fail at commit 1 from now, when half of its record is written.
Now have the vault store something, for example with vault backend_key or vault counter
inc 0. The device then restarts, and journal show has what is left.
This power cut is simulated. On a board, you can pull the cable instead.
vault:~$ vault backend_key
```

After the restart, the log ends with two segments and half a commit:

```text
vault:~$ journal show
...
  at  288  segment of 4      keys, 40 bytes at 64, commits itself
  at  352  segment of 5      keys, 8 bytes at 16
  at  384  segment of 5      data, 1 byte at 1
  at  408  NOT A VALID RECORD: the log ends here, and this change doesn't count
  Commit 5 is missing, so its 2 segments don't count. The data is as it was before them.
```

So the vault still has no key of the server, as before the command, and you can send `vault backend_key` again. In a build for memory like RRAM, the device writes a stop record over the half commit when it starts again, and `show` prints that instead.

The `journal` commands need two calls to the secure world that a product must not have. They're there only in a build with `CARDLANG_TFM_DEMO` ([the demo build](../README.md#the-demo-build)). In a build without it, the commands say so.

## The sources

- `src/vault_client.c`, with `src/vault_cbor.c`: the vault's client, which builds the requests, calls the partition and reads the answers. It doesn't use the shell, so firmware can use it as an example.
- `src/backend.c`: the server's side of a signed command.
- `src/journal_client.c`: the two calls about the journal.
- `src/vault_commands.c`, `backend_commands.c`, `tfm_commands.c`, `attack_commands.c` and `journal_commands.c`: the commands, and `src/shell_vault.c` what they share.
- `src/fuzz_commands.c`: malformed calls, for testing ([below](#malformed-calls)).
- `src/call_pause.c`: a pause after each call to the secure side, which the Connect Kit's USB controller needs ([below](#on-the-nrf54l15)).
- `boards/`: the settings that differ between QEMU and the nRF54L15.
- `browser/`: QEMU for WebAssembly, and what else the guide's page needs.
- `west.yml`: the workspace's manifest, with the 9 repositories of Zephyr that the build needs.

## Building

This section builds the shell for QEMU, with Zephyr v4.5.1 and the TF-M 2.3.1 that Zephyr brings. You need Linux, with CMake, Ninja and Python 3.12 or later. The first step makes a workspace of about 1 GB, with Zephyr and its toolchain, the Zephyr SDK 1.0.1. You do this once, from the repository root:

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

The script compiles the vault too. The result is `<build folder>/zephyr/tfm_merged.hex`, with the bootloader and the software of both worlds in one file. CMake options can follow the build folder:

| Option | What it does |
|---|---|
| `-DCARDLANG_TFM_DEMO=OFF` | Leaves out the calls behind the `journal` commands |
| `-DCARDLANG_TFM_OVERWRITE=ON` | Makes the journal's region act as RRAM and MRAM do |
| `-DCONFIG_CARDLANG_SHELL_FUZZ=y` | Adds the command `fuzz` |

## Running

```bash
qemu-system-arm -M mps2-an521 -nographic -device loader,file=<build folder>/zephyr/tfm_merged.hex
```

The Tab key completes commands. To quit QEMU, press Ctrl+A and then X. QEMU doesn't keep the flash's content, so each start of QEMU is a new device. A restart of the device inside QEMU keeps what is stored.

The guide's page runs the same firmware in the browser, and [`browser/`](browser/README.md) builds what it needs.

## Testing

`tests/tfm_shell.py` types the shell's commands and checks the answers. It verifies the signatures, cuts the power in the middle of several changes, and compares what `journal` shows with QEMU's flash. With the `cardlang` package installed, from the repository root:

```bash
uv run python -I tests/tfm_shell.py <build folder>
```

For a build with `-DCARDLANG_TFM_DEMO=OFF`, add `--without-demo`, and the test checks that the `journal` commands are refused. For a build with the fuzzer, `--fuzz 5000` also sends 5,000 malformed calls ([below](#malformed-calls)). GitHub builds the shell in three ways and runs the test on each (`.github/workflows/tfm.yml`).

The test runs on the nRF54L15 too, with the variables that [the board's instructions](../boards/nrf54l15-connectkit/README.md#writing-it-to-the-kit-and-running-the-checks) set. It **erases the chip** at the start of each part, two or three times in all. The test can't read a board's flash, so it leaves out the comparison there.

## On the nRF54L15

The board is Makerdiary's nRF54L15 Connect Kit. The build uses the nRF Connect SDK (NCS), Nordic's own version of Zephyr and TF-M. Make its workspace and set up the environment as [the board's instructions](../boards/nrf54l15-connectkit/README.md#building-with-ncs) describe. Then, from the repository root:

```bash
CARDLANG_TFM_SHELL=ON ports/tfm/ncs/build.sh <build folder>
```

This compiles the vault too, and includes the `journal` commands. CMake options can follow the build folder, such as `-DCONFIG_CARDLANG_SHELL_FUZZ=y`.

The next commands write the firmware to the chip, restart it and open the shell in a serial terminal. **Writing it erases the whole chip,** with any vault on it. The kit has two serial ports. In this example, `COM7` is the chip's console, where the shell is, and `COM8` belongs to the kit's own controller, which restarts the chip. Any serial terminal works, at 115200 baud.

```bash
uv run python ports/tfm/boards/nrf54l15-connectkit/new_device.py <build folder>
uv run python ports/tfm/boards/nrf54l15-connectkit/reset.py COM8
uv run python -m serial.tools.miniterm COM7 115200
```

What differs from QEMU:

- **The vault stays.** The chip keeps its data without power, so a locked vault stays locked. To get a new one, you have to erase the chip.
- **A forbidden read** ends in Zephyr's fault handler, which names the address, then restarts the chip:
  ```text
  vault:~$ attack read secure
  Reading address 0x20000000, in the secure world's memory.
  If the hardware blocks the read, the device restarts.
  E: ***** SECURE FAULT *****
  E:   Address: 0x20000000
  E:   Attribution unit violation
  ```
- **The power can really fail.** Pull the cable during `vault counter run 0`. After the restart, `vault counter read 0` gives the last value shown or a few more, because the last lines are lost on their way to the PC. It never gives less.
- **Each call to the secure world takes 3 ms longer.** The kit's USB controller can lose characters that follow a pause of 1 to 3 ms in the output, so the shell makes every pause longer (`CONFIG_CARDLANG_SHELL_CALL_PAUSE_MS`). The same can happen to its input, so a script should send whole lines.

## Malformed calls

The vault's partition has to survive anything that the normal world sends it. `fuzz <first> <count>`, in a build with `-DCONFIG_CARDLANG_SHELL_FUZZ=y`, sends calls that no honest program makes: wrong types, too many vectors, lengths at the limits, addresses that the caller may not use, and commands to the vault with random bytes in them. Some go to the partition's private flash service, which has to refuse the normal world. After each call, the partition must still answer.

A call follows from its number, so `fuzz 1234 1` sends the same one again. If a call restarts the device, `fuzz <first> <count> v` finds it, because it prints each call before making it. A random command can also be a valid one and change what the vault stores.

On the nRF54L15, the fuzzer leaves out one kind of address, which restarts the chip: one where there is no memory ([why](../README.md#the-service)).
