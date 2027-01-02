# CardLang in a desktop simulator

You can develop and test a CardLang applet without the device it's meant for. The tools include a simulator, which runs the same compiled applet on your computer and takes the place of the device's storage, keys and cryptography. It works with the debugger in VS Code, so you can stop an applet at any line and look at its data.

The applet on this page is one of CardLang's examples, a FIDO2 security key of about 2,000 lines. First you'll send it a few commands from a file, and stop it in the middle of one. Then you'll connect it to your browser, register a passkey with it on a real website, and stop it there too, while the browser waits.

## Get the example

1. Install the CardLang extension in VS Code, as [chapter 1](01-getting-started.md#what-you-need) describes.
2. Get the examples with [Git](https://git-scm.com/downloads), and open the folder in VS Code:

    ```bash
    git clone https://github.com/cardlang/cardlang.git
    ```

    VS Code asks whether you trust the authors of the files. The extension only works in a folder you trust. If the window says **Restricted Mode**, click that and then **Trust**.

3. Open `examples/fido2/getinfo.scenario`. If the extension offers to set up its toolchain, click **Set Up** and wait for it to finish. The offer hides after a few seconds, but you can still find it under the bell at the bottom right.

## Send it a command

The file you've opened is a *scenario*. It plays the part of the browser, and lists what to send to the applet and what to expect back. This is how it begins:

<!-- check: none -->
```scenario
install
power_on
select   # SELECT returns FIDO_2_0
expect sw 9000
command 80 10 00 00 04   # authenticatorGetInfo
expect sw 9000
```

The simulator installs the applet on a new device, switches the device on and selects the applet. Then it sends a command. The last byte, `04`, is FIDO2's *getInfo*, with which a browser asks a key what it can do. `9000` is the ISO 7816 status word for success.

Open the Command Palette with Ctrl+Shift+P, or Cmd+Shift+P on a Mac, and run **CardLang: Run Scenario**. You'll see each step with its result, and at the end that the scenario passed.

## Stop inside it

Now run the same scenario in the debugger. Open `examples/fido2/ctap.card`, the part of the applet that receives FIDO2's commands, and find these lines in the function `ctap`:

<!-- check: excerpt examples/fido2/ctap.card -->
```cardlang
    if code == CTAP_GET_INFO {
        return get_info(inout response);
    }
```

Set a breakpoint on the second line. Then go back to `getinfo.scenario` and press F5.

The debugger stops on the line you marked, in the middle of the *getInfo* command. The Variables panel shows the function's variables under **Locals**. `message` has the byte `04` that the scenario sent, and `response` is still all zeros. The Call Stack panel shows how the applet got here, down to the step of the scenario that sent the command.

Press F11 to step into `get_info`, and then F10 to go on line by line. With each step, more of the answer appears in `response`. F5 lets the scenario run to its end. Remove the breakpoint afterwards, or it will also stop your browser's commands later on.

You can work on any applet in this way, and [chapter 9](09-testing-and-debugging.md) describes scenarios and the debugger in full. In the rest of this page, a browser takes the place of the scenario.

## Connect it to your browser

This part needs Linux or Windows. We haven't tried it on a Mac.

!!! warning "A key for testing only"
    The simulated key keeps its private keys in a file on your disk, unencrypted. Only use it on test sites such as webauthn.io, not for a real account.

The browser reaches the simulated key through a *virtual smart card reader* called vpcd. To the operating system, that's an ordinary card reader, and the simulated key is a card in it.

Windows looks for security keys in card readers too, so the browser finds this one. Browsers on Linux only look for them on USB. There you also need a *bridge*, a small service that finds the card in the reader and presents it as a USB key.

### On Linux

Install the smart card service and the virtual reader. On Ubuntu and Debian:

```bash
sudo apt install pcscd vsmartcard-vpcd
```

For the bridge, use [token2-fido-bridge](https://github.com/token2/token2-fido-bridge), an open-source project by the security key maker Token2. Its [releases](https://github.com/token2/token2-fido-bridge/releases) have packages for Debian, Ubuntu and Fedora. Download the one for your system and install it. On Ubuntu and Debian:

```bash
sudo apt install ./token2-fido-bridge_*.deb
```

The package starts a service that runs as root, because it creates a USB device. It works with any FIDO card in any reader, and your browser sees a key only while such a card is present.

Use Chromium or Chrome, because Firefox gives up too soon when you stop at a breakpoint. On Ubuntu, Chromium is a snap, which runs in a sandbox, and the bridge's package lets only Firefox's snap use the key. This command lets Chromium's snap use it too:

```bash
echo 'SUBSYSTEM=="hidraw", KERNELS=="0003:349E:0001.*", TAG+="snap_chromium_chromium"' | sudo tee /etc/udev/rules.d/60-token2-chromium.rules
```

A browser that isn't a snap doesn't need this.

### On Windows

Install the driver from [vsmartcard's releases](https://github.com/frankmorgner/vsmartcard/releases). Its install script adds the project's own certificate to the certificates your whole computer trusts, and it may ask for Windows' test-signing mode, which weakens driver signing. If you'd rather not do that on your own computer, use a virtual machine, or follow the Linux steps in one. The [virtual card's README](https://github.com/cardlang/cardlang/blob/main/src/cardlang/card/README.md#setting-up-the-reader) has the details.

## Start the key

Open `examples/security-key.json` in VS Code and press F5.

This file describes a card with two applets, the security key and PIV, an identity card that you won't use here. F5 starts the card in the simulator, with the debugger attached, and puts it in the virtual reader. The Debug Console says `connected to the virtual reader`, and then shows each command the card gets.

## Register a passkey

Open [webauthn.io](https://webauthn.io) in your browser, type any user name, and click **Register**. If the browser asks where to save the passkey, choose the security key. The first time, it asks you to make up a PIN for the key. Any four characters will do.

On Windows, when you're asked to insert or touch your security key, click **Tap card** in VS Code's status bar.

The site says that the registration worked, so the applet has made a key pair for it. Click **Authenticate** to sign in with the new passkey.

## Stop while the browser waits

The breakpoint works as it did with the scenario, except that the command now comes from the browser.

Open `examples/fido2/make-credential.card`, find the function `make_credential`, and set a breakpoint on this line:

<!-- check: excerpt examples/fido2/make-credential.card -->
```cardlang
    var requested: Extensions = attempt read_extensions(ref params, positions[MC_EXTENSIONS]);
```

Then go to webauthn.io, type a new user name and click **Register** again. Once you've typed the PIN, the debugger stops on that line, and the browser waits.

![VS Code stopped inside the key, next to a browser that waits for it](assets/passkey-breakpoint.png)

Under **Locals**, `params` is the browser's request, as it arrived. `rp_hash` is the SHA-256 hash of the site's name, `webauthn.io`. The key ties the new passkey to that hash, so another site can't use it. `uv` stands for "user verified", and is `true` because you typed the right PIN.

If you go on with F10, you'll see the applet make the key pair and sign the answer. Press F5 to let it run, and the browser finishes the registration.

Browsers give up on a key that takes too long to answer. With this bridge on Linux, Chromium waits for 20 seconds, and Firefox only for 2. If yours gives up, press F5 in VS Code and start again on the website.

[Chapter 10](10-a-real-applet.md) goes through the code of this applet. If you'd like to see an applet on a microcontroller, go to [CardLang on TF-M](vault-shell.md).

## If something goes wrong

| What you see | What to do |
|---|---|
| `nothing listens there` in the Debug Console | The reader service isn't running. On Linux, it stops when no program uses it. Check that the bridge runs, with `systemctl status token2-fido-bridge` |
| `another card seems to be in the virtual reader` | The reader takes one card at a time. Stop the other one, which may be in a *Run Card* terminal or in another VS Code window |
| `has changed since the state was saved` | You changed an applet. Delete `examples/build/security-key.state` |
| The browser on Linux doesn't find a key | Check that the bridge runs, as above. In Chromium on Ubuntu, check that you ran the command for its snap. Then close the browser, start the card, and open the browser again |
| `You don't have an extension for debugging JSON` | VS Code doesn't trust the folder yet, or the extension is still starting. Trust the folder and press F5 again |
| `Your device can't be used with this site` when you register | You may have clicked the browser's suggestion to use a passkey, which can cover the **Register** button. It starts a sign-in, and the new key has no PIN yet. Close the message, press Esc to hide the suggestion, and click **Register** |
| The browser on Windows keeps asking for the key | Click **Tap card** in VS Code's status bar |

## Clean up

On Ubuntu and Debian, this removes the bridge, the virtual reader and the rule for Chromium:

```bash
sudo apt remove token2-fido-bridge vsmartcard-vpcd
sudo rm -f /etc/udev/rules.d/60-token2-chromium.rules
```

On Windows, run the uninstall script that came with the driver.
