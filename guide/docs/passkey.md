# A passkey in your debugger

Here you'll register a passkey on a website, using a security key that runs in VS Code. With a breakpoint in the key's code, the debugger stops inside the applet while the browser waits for its answer.

The security key is the FIDO2 example, an applet of about 2,000 lines in CardLang. You don't need to know the language to follow along. If you'd like to learn it, start with [chapter 1](01-getting-started.md).

You need Linux or Windows. We haven't tried it on a Mac.

!!! warning "A key for testing only"
    The virtual key keeps its private keys in a file on your disk, unencrypted. Only use it on test sites such as webauthn.io, not for a real account.

## How it fits together

The applet runs in the debugger, behind a *virtual smart card reader* called vpcd. To the operating system, it's a card in an ordinary reader.

Windows looks for security keys in card readers itself, so the browser finds this one. Browsers on Linux only look for them on USB, so you also need a *bridge*, a small service that finds the card in the reader and presents it as a USB key.

## Set up the reader on Linux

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

## Set up the reader on Windows

Install the driver from [vsmartcard's releases](https://github.com/frankmorgner/vsmartcard/releases). Its install script adds the project's own certificate to the certificates your whole computer trusts, and it may ask for Windows' test-signing mode, which weakens driver signing. If you'd rather not do that on your own computer, use a virtual machine, or follow the Linux steps in one. The [virtual card's README](https://github.com/cardlang/cardlang/blob/main/src/cardlang/card/README.md#setting-up-the-reader) has the details.

## Put the key in the reader

1. Install the CardLang extension in VS Code, as [chapter 1](01-getting-started.md#what-you-need) describes.
2. Get the examples with [Git](https://git-scm.com/downloads), and open the folder in VS Code:

    ```bash
    git clone https://github.com/cardlang/cardlang.git
    ```

    VS Code asks whether you trust the authors of the files. The extension only works in a folder you trust. If the window says **Restricted Mode**, click that and then **Trust**.

3. Open `examples/security-key.json`. If the extension offers to set up its toolchain, click **Set Up** and wait for it to finish. The offer hides after a few seconds, but you can still find it under the bell at the bottom right.
4. Press F5.

The file describes a card with two applets, FIDO2 and PIV, and F5 puts that card in the reader with the debugger attached. The Debug Console says `connected to the virtual reader`, and then shows each command the card gets.

## Register a passkey

Open [webauthn.io](https://webauthn.io) in your browser, type any user name, and click **Register**. If the browser asks where to save the passkey, choose the security key. The first time, it asks you to make up a PIN for the key. Any four characters will do.

On Windows, when you're asked to insert or touch your security key, click **Tap card** in VS Code's status bar.

The site says that the registration worked. Click **Authenticate** to sign in with the new passkey.

## Stop inside the key

1. Open `examples/fido2/make-credential.card` and find the function `make_credential`. Set a breakpoint on this line, by clicking to the left of its line number:

    ```text
    var requested: Extensions = attempt read_extensions(ref params, positions[MC_EXTENSIONS]);
    ```

2. On webauthn.io, type a new user name and click **Register** again.

Once you've typed the PIN, the debugger stops on that line, and the browser waits.

![VS Code stopped inside the key, next to a browser that waits for it](assets/passkey-breakpoint.png)

The Variables panel shows the function's variables under **Locals**. `params` is the browser's request, as it arrived. `rp_hash` is the SHA-256 hash of the site's name, `webauthn.io`. The key ties the new passkey to that hash, so it can't be used on another site. `uv` is `true` because you typed the right PIN.

Press F10 to go on line by line, and you'll see the applet make the key pair and sign the answer. Press F5 to let it run, and the browser finishes the registration.

Browsers give up on a key that takes too long to answer. With this bridge on Linux, Chromium waits for 20 seconds, and Firefox only for 2. If yours gives up, press F5 in VS Code and start again on the website.

## Change the key

You can also change what the key does. To make it claim to be full whenever a site asks for a new passkey, add this line to `make_credential`, above the one with the breakpoint:

```text
require false else IsoError.CtapKeyStoreFull;
```

Stop the debugger with Shift+F5. A card refuses stored data that was saved by a different version of its applets, so also delete `examples/build/security-key.state`, which holds the PIN and the passkeys. Then go back to `security-key.json`, press F5 and register again. The key is new, so it needs a PIN again. The browser now says that the security key has no space left.

Remove the line and delete the state file again to get the working key back.

The same applet also runs on a microcontroller, inside the secure side of Trusted Firmware-M. [Chapter 10](10-a-real-applet.md) goes through how it's built.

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
