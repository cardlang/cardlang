---
hide:
  - navigation
  - toc
---

# Attack a device vault

<div class="cl-shell-page" markdown>
<div markdown>

This page gives you a shell on a microcontroller. An applet written in CardLang runs next to it, out of the shell's reach, and you can try to break into it.

The microcontroller has Arm TrustZone-M, which divides a chip into two worlds. The firmware runs in the normal world, and here the firmware is the shell. The secure world runs [Trusted Firmware-M](https://www.trustedfirmware.org/projects/tf-m/) (TF-M), and in it the *device vault*, the applet you'll attack. The vault keeps the device's private key and signs with it, encrypts data for the firmware, and has counters that never go down. If the shell is refused something, malware in the firmware would be refused it too.

Click **Start the device**. It's emulated by QEMU, which runs in your browser, so the first start downloads about 6 MB. Nothing you type leaves the page. Then type the commands, or let the buttons type them.

## A new device

```{ .text .cl-commands }
vault info
vault pubkey
```

The vault made its key pair by itself when it was installed. It gives out the public key, and has no command that gives out the private one.

A new vault is in its provisioning phase, when the manufacturer gives it the public key of the server that will send it commands. Locking the vault ends that phase for good, so `vault lock` asks first.

```{ .text .cl-commands }
vault backend_key
vault lock
yes
```

Now it can sign. This takes a second or more in the browser, and about 2 ms on the real chip further down.

```{ .text .cl-commands }
vault sign hello
```

The answer includes the OpenSSL commands that check the signature on your computer.

## Change its data

The firmware often has to store secrets, such as a Wi-Fi password. The vault can seal them for it. The firmware gets a *blob* back, encrypted with a key that only the vault has, and can keep that anywhere.

```{ .text .cl-commands }
vault seal wifi "my password"
vault unseal wifi
attack flip wifi 40
```

The attack changes a single bit of the blob, and the vault notices, because the encryption also authenticates the data. You can pick any other byte.

An attacker could leave the blob as it is and bring back an old one instead, with an old password or an old configuration in it. So each blob is tied to one of the vault's counters. When an update raises the counter, the older blobs stop working.

```{ .text .cl-commands }
attack rollback wifi
```

## Repeat a command

The server signs its commands, and the vault checks them for the firmware. Here the shell plays the server too, so the device also has to compute the server's signature, which takes a few seconds in the browser.

```{ .text .cl-commands }
backend send "open the door"
attack replay
```

The attacker has recorded the command and sends it again. Its signature is still genuine, but each command has a number, and the vault only accepts a number that's higher than the last one.

## Reach into the secure world

The shell can read its own memory. To get at the vault's memory it can try a trick, and pass TF-M an address there as if it were a buffer of its own.

```{ .text .cl-commands }
attack read ordinary
attack pointer
```

TF-M checks every address against the caller's rights, and refuses. The shell can still try to read the secure world's memory directly.

```{ .text .cl-commands }
attack read secure
vault info
```

The hardware blocks the read. TF-M then restarts the device, which takes a few seconds here. The vault is still locked, and it still has its key and its counters.

## Cut the power

A device can lose power at any moment, also in the middle of a change. `journal cut` lets you choose the worst one, when the record that completes a change is only half written.

```{ .text .cl-commands }
journal cut
vault counter inc 1
vault counter read 1
journal show
```

After the restart the counter still has its old value. You can see the reason in the last lines of `journal show`. The log ends with a record that isn't valid, so the change it belongs to doesn't count. [Chapter 6](06-state.md) explains how an applet uses this.

## Keep going

`help` lists all the commands, and the Tab key completes them. `attack export_key` and `attack session` are two attacks this page left out. After `journal watch on`, every command also shows what it stores. **New device** starts again with a new vault.

The shell and its commands are described in [its README](https://github.com/cardlang/cardlang/blob/main/ports/tfm/shell/README.md), and the vault is one of [the example applets](https://github.com/cardlang/cardlang/tree/main/examples/device-vault).

## What it doesn't show

Nothing on this device is secret. Its random numbers aren't random, and TF-M uses its published test keys. The emulator shows how the two worlds behave, but it isn't a security boundary itself.

All the attacks come from the normal world. The page doesn't show what someone with a real board and a debug probe can do. That depends on the chip and on secure boot, which this demo doesn't have.

## Run it on your computer

Download [vault-shell.hex](https://cardlang.github.io/cardlang/vault-shell/vault-shell.hex), the firmware of both worlds in one file, and start it in [QEMU](https://www.qemu.org/download/):

```bash
qemu-system-arm -M mps2-an521 -nographic -device loader,file=vault-shell.hex
```

It's faster than in the browser. Ctrl+A and then X ends it, and each start is a new device.

## Run it on a board

The same shell runs on Nordic's nRF54L15. We use Makerdiary's Connect Kit, and [the README](https://github.com/cardlang/cardlang/blob/main/ports/tfm/shell/README.md#on-the-nrf54l15) describes how to build the firmware and write it to the chip. There the keys and random numbers come from the chip, and a locked vault stays locked until you erase it. You can also cut the power for real. Start `vault counter run 0`, pull the cable, plug it in again, and read the counter.

## The software on this page

QEMU is free software under the GNU General Public License, version 2. This page runs QEMU 11.2.0 with a small patch. You can download [the source of this build](https://github.com/cardlang/cardlang/releases/tag/qemu-wasm-11.2.0-1), with its libraries, the patch and the build script. The licences are in two files, one for [QEMU](https://cardlang.github.io/cardlang/vault-shell/licences-qemu.txt) and one for [the firmware](https://cardlang.github.io/cardlang/vault-shell/licences-firmware.txt). The terminal is [xterm.js](https://xtermjs.org/), from the jsDelivr CDN.

</div>
<div class="cl-shell" id="cl-shell" markdown="0">
  <div class="cl-shell-bar">
    <button id="cl-shell-start" class="md-button md-button--primary">Start the device</button>
    <button id="cl-shell-again" class="md-button" hidden>New device</button>
    <span id="cl-shell-status" role="status"></span>
  </div>
  <div id="cl-shell-terminal"></div>
</div>
</div>
