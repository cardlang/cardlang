---
hide:
  - navigation
  - toc
---

# CardLang on TF-M

<div class="cl-shell-page" markdown>
<div markdown>

This page has a CardLang applet running in Trusted Firmware-M (TF-M), on a microcontroller with TrustZone-M. The microcontroller is emulated in your browser. You get a shell in its normal world, from which you can use the applet and then attack it.

## What runs here

TrustZone-M splits an Arm microcontroller into a *normal world*, where the device's firmware runs, and a *secure world* with memory of its own. The hardware blocks the normal world's access to that memory, so the firmware has to call the secure world for anything it keeps there.

[TF-M](https://www.trustedfirmware.org/projects/tf-m/) is open-source firmware for the secure world. Its services, such as cryptography and secure storage, run in *partitions*, and a device maker can add more of them. The CardLang VM runs in a partition like that, together with its applets, and the firmware calls an applet through TF-M.

On this page, QEMU emulates Arm's MPS2 AN521 board, which has a Cortex-M33. The normal world runs Zephyr, an open-source RTOS, and the shell is a Zephyr application.

<div class="cl-worlds" markdown="0">
<div>Your browser
<div>QEMU, emulating the MPS2 AN521
<div class="cl-worlds-pair">
<div>Normal world
<div>Zephyr
<div class="cl-worlds-end">The shell</div>
</div>
</div>
<div class="cl-worlds-secure">Secure world
<div>TF-M
<div>The CardLang VM
<div class="cl-worlds-end">The device vault, an applet</div>
</div>
</div>
</div>
</div>
</div>
</div>
</div>

## The device vault

The applet here is the *device vault*, one of [CardLang's examples](https://github.com/cardlang/cardlang/tree/main/examples/device-vault). In this tour, the device is an irrigation controller that gets its commands from a server. The vault does the work that needs a secret:

- It has the device's private key and signs messages with it, so the server can tell which device they come from.
- It wraps secrets that the firmware has to store.
- It checks that a command really comes from the server.

The firmware asks for these things and gets the results, but it never gets a key. Malware that takes over the firmware can still ask the vault for a signature, as the firmware could. It can't copy the key and use it somewhere else.

In a product, the firmware would make these calls itself. Here you make them from the shell. The `vault` commands are what the firmware would ask for. The `backend` command plays the server, and the `attack` commands do what malware in the firmware could try.

## Start the device

Click **Start the device**. Your browser downloads about 6 MB the first time, and then the device starts. Nothing you type leaves the page.

The two red lines at the top are TF-M's warnings that this device uses test keys. Then the shell introduces itself and shows its prompt, `vault:~$`. You can type the commands below yourself, or click **Type it** on a block of them. The blocks build on each other, so go through them in order.

Start by asking the vault for its state and its public key.

```{ .text .cl-commands }
vault info
vault pubkey
```

The vault is still in its provisioning phase, which would take place in the factory. It made its key pair by itself when it was installed. The server gets the public key, and the vault has no command that gives out the private key. The counters come up [later](#bring-back-an-old-password). The PCRs are for measured boot, which this tour leaves out.

The vault also needs the server's public key, to check commands with. After that, `vault lock` ends the provisioning. This can't be undone, so the command asks first.

```{ .text .cl-commands }
vault backend_key
vault lock
yes
```

## Sign a message

The vault is now in use, and can sign messages for the firmware.

```{ .text .cl-commands }
vault sign hello
```

This takes a second or more in the browser, and about 2 ms on [the real chip](#run-it-on-a-board) we use. The answer has the signature, followed by the OpenSSL commands that check it. The server would check it in the same way.

## Seal a password

The controller needs its Wi-Fi password at every start, so the firmware has to keep it in flash. In the clear, anyone who reads out the flash would have it. If the firmware wrapped it with a key of its own, that key would be in the same flash.

The vault has a wrapping key, an AES-256 key that it generated when it was installed and never gives out. `vault seal` wraps a secret with it, using AES-GCM, so the result is both encrypted and authenticated. `vault unseal` checks and unwraps it.

```{ .text .cl-commands }
vault seal wifi "my password"
vault unseal wifi
```

The long line of hex digits is the wrapped password, called a *blob*. The vault doesn't keep it. It returns the blob to the firmware, which would now write it to its flash. The shell only remembers it, under the name `wifi`, so that you don't have to type the digits. `vault unseal wifi` sends the blob back to the vault, which unwraps it and returns the password.

Somebody who reads out the flash now gets the blob, and can't open it without this vault. They could still try to change it. The next command flips one bit in byte 40 of a copy, and asks the vault to unseal the copy.

```{ .text .cl-commands }
attack flip wifi 40
```

The answer is `BadBlob`, because the blob no longer matches its authentication tag.

## Bring back an old password

Suppose the password has leaked and you change it. The firmware seals the new one and stores the new blob over the old one. An attacker who has a copy of the old blob can write it back to the flash. The vault made that blob and nobody has changed it, so its tag is right, and the controller would use the leaked password again.

The vault prevents this with its counters. There are eight of them, and they can only go up. Each time the vault seals a text, it also puts the current value of a counter into the blob, counter 0 if you don't name another. When it unseals a blob, it compares the value in the blob with the counter. If the counter is higher by now, the blob is out of date, and the vault refuses it. So when the password changes, the firmware first raises the counter and then seals the new password:

```{ .text .cl-commands }
vault counter inc 0
vault seal wifi2 "new password"
vault unseal wifi2
```

You can see the counter's value at the start of the two blobs. Without the spaces, `wifi` begins with `01 00 00000000`, and `wifi2` with `01 00 00000001`. The first byte is the format, the second is the counter's number, and the next four are its value. Now bring back the old blob:

```{ .text .cl-commands }
vault unseal wifi
attack flip wifi 5
```

The vault answers `RolledBack`, because the blob says 0 and the counter is at 1. The second command is a try to get around that. It changes the 0 in the blob to 1, but the tag covers the counter's value too, so the answer is `BadBlob`.

## Send a command to the device

Now the server tells the controller to start the pump. It signs the command with its private key, and the vault checks the signature with the public key it got before the lock. The shell plays the server here, so the emulated device has to do the server's work as well. In the browser this can take 20 seconds.

```{ .text .cl-commands }
backend send "start the pump"
attack replay
```

In the attack, somebody has recorded the command on its way to the controller and sends it again later. The signature is still right. That's why the server also gives each command a number, which is part of what it signs. The vault remembers the last number it accepted and takes only higher ones. In the applet, these two lines do it:

<!-- check: excerpt examples/device-vault/commands.card -->
```cardlang
    require sequence > last_sequence else VaultError.Replayed;
    last_sequence = sequence;
```

`last_sequence` is a *persistent* variable. CardLang stores it in flash with every assignment, so the vault still knows the number after the device has been switched off.

## Cut the power

The power can fail while the vault is storing something, and that must not leave half a change behind. The vault's data is kept in flash together with a log. Every change is first added to the log, as a record with a checksum. If the power fails while a record is being written, its checksum is wrong, and after the restart the record is ignored.

`journal cut` prepares such a failure. When the vault next stores something, the device stops halfway through the record that completes the change, and restarts.

```{ .text .cl-commands }
journal cut
vault counter inc 1
vault counter read 1
journal show
```

`vault counter inc 1` should have raised counter 1 to 1, but the device restarted before the change was complete, so the counter is still at 0. `journal show` lists the records of the log. The last one is marked `NOT A VALID RECORD`, and that's the one that was cut.

The applet has no code for any of this, because every assignment to a persistent variable works this way in CardLang. [Chapter 6](06-state.md) of the guide explains it, and shows how to group several changes so that either all of them happen or none.

## Look around

`help` lists all the commands, and the Tab key completes what you type. There are more attacks, too. `attack read secure` and `attack pointer` try to get at the vault's memory directly, and TrustZone-M and TF-M stop them. After `journal watch on`, the shell shows what each command stores in flash. **New device** gives you a new vault, which isn't locked yet.

If you'd like to write an applet yourself, start with [chapter 1](01-getting-started.md). To find out more about CardLang in TF-M, read the [description of the port](https://github.com/cardlang/cardlang/blob/main/ports/tfm/README.md). The shell has [its own README](https://github.com/cardlang/cardlang/blob/main/ports/tfm/shell/README.md).

## What this page can't show

QEMU shows how the two worlds behave, but it doesn't protect anything, since whoever runs it can read all of the device's memory. TF-M also uses its published test keys here, and predictable random numbers.

All the attacks on this page come from software in the normal world. Someone who has the device in their hands can try more, for example with a debug probe, or by replacing the firmware. Protection against that comes from the chip and from secure boot, and this demo doesn't have secure boot.

## Run it on your computer

You can run the same device outside the browser, where it's faster. Install [QEMU](https://www.qemu.org/download/), download [vault-shell.hex](https://cardlang.github.io/cardlang/vault-shell/vault-shell.hex), which has the software of both worlds, and start it:

```bash
qemu-system-arm -M mps2-an521 -nographic -device loader,file=vault-shell.hex
```

To quit QEMU, press Ctrl+A and then X. Each start gives you a new device.

## Run it on a board

The shell also runs on a real microcontroller, Nordic's nRF54L15. We use Makerdiary's Connect Kit, and [the shell's README](https://github.com/cardlang/cardlang/blob/main/ports/tfm/shell/README.md#on-the-nrf54l15) describes how to build the firmware and write it to the board. The chip supplies its own keys and random numbers there, and a locked vault stays locked until you erase the chip.

You can also cut the power for real. Start `vault counter run 0`, which keeps raising a counter, and pull the cable. When you plug it in again, `vault counter read 0` shows the last value that was stored.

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
