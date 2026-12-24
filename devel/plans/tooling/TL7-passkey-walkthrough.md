# TL7: a passkey in the debugger, from start to finish: plan

Planned 2026-12-23, on the branch `passkey-walkthrough`. A reader installs the VS Code extension, presses F5 on the example security key, registers a passkey on webauthn.io in their own browser, and stops at a breakpoint inside the applet while the browser waits. This works today on Windows and on Linux, but no single page explains how. This plan adds that page, and fixes the problems a reader would run into.

## 1. What there is now

**Tried on 2026-12-23,** on Ubuntu 24.04 in WSL, with Chromium 159 (snap):

- registering and signing in work, with a PIN, on a local page that verifies the signature and on webauthn.io;
- with the extension in the Linux VS Code, a breakpoint in `make-credential.card` stops the applet, and the browser waits. For how long wasn't measured;
- the extension was the build of `main` from GitHub, not the published 0.3.0.

**The path on Linux.** Browsers there look for security keys on USB only, not in card readers, so a *bridge* presents the card as a USB key:

> applet in the debugger → vpcd (the virtual reader) → pcscd → bridge → `uhid` (a kernel module) → browser

`uhid` comes with the kernels of Debian, Fedora, openSUSE and Ubuntu (in Ubuntu's extra modules package, which its desktop kernel brings). WSL's kernel doesn't have it.

**The path on Windows** needs no bridge, because Windows' own WebAuthn service reads card readers. It needs vsmartcard's driver, whose installer adds the project's certificate to the machine's trusted roots.

**Problems for a reader:**

1. The steps are spread over the guide's chapters 7 and 9, the extension's README, the virtual card's README and the FIDO2 example's. None of them mentions a bridge, and none says that a browser on Linux doesn't see the card without one.
2. The published extension is 0.3.0, of 2026-11-29. The FIDO2 example has gained discoverable credentials, credProtect and hmac-secret since.
3. With *Run Card* still running in a terminal, *Debug Card* said "waiting for the virtual reader", as if the reader were missing.
4. Ubuntu's pcscd stops when nothing uses it, and vpcd's port goes with it. A card started then waits. The bridge's first request should wake it, but that hasn't been tried on its own.
5. The bridge tried, [fido2-hid-bridge](https://github.com/BryanJacobs/fido2-hid-bridge), needed a Python environment made by hand, a system package for pyscard, and root.

## 2. The work

1. **Choose the bridge (P1).** Try [token2-fido-bridge](https://github.com/token2/token2-fido-bridge) (C++, MIT), which has packages for Ubuntu, Debian and Fedora and runs as a service. First read its source, and build it from that source for the trial. Then compare it with fido2-hid-bridge:
   - registering and signing in, in Chromium and in Firefox;
   - how long each lets the browser wait at a breakpoint: 30 seconds, 1 minute, 2 minutes;
   - whether a card started while pcscd sleeps gets connected by the browser's first request;
   - what each leaves behind when it's removed.
2. **Say what the card is waiting for** (`src/cardlang/card/vpcd.py`), for `clc card` and *Debug Card* alike:
   - connection refused: the reader service isn't running, and on Linux it starts when something asks for a card;
   - connected, or connecting, but nothing asked for within a few seconds: another card is probably in the reader. vpcd serves one card at a time, on Linux and on Windows.

   `tests/card_check.py` gets both cases, against a socket that refuses and one that never answers.
3. **Debug Card and a running card (P2).** The extension knows when its own *Run Card* terminal is running. *Debug Card* then offers to stop it first.
4. **The page (P3),** in the guide. It covers:
   - what happens, with a screenshot of VS Code stopped in the applet beside the browser;
   - setting up the reader, for Linux first and then for Windows, with the certificate warning as it stands in the virtual card's README;
   - on Linux, the bridge: what it is, installing it, and removing it;
   - opening the example, F5, registering, the breakpoint, signing in. It names the line to stop at and what to look at there;
   - changing the applet, building it again and seeing the browser's answer change;
   - a warning that the key is for testing only, because its private keys are in an unencrypted file;
   - what to do when it doesn't work: a card already in the reader, a sleeping reader service, a browser that gave up.
5. **The other documents** link to the page instead of repeating it: the root README's section on the extension, the guide's chapters 7 and 9, and the READMEs of the extension, the virtual card and the FIDO2 example. The virtual card's README says that browsers on Linux need a bridge.
6. **Release the extension (P4),** as 0.4.0, once 2 and 3 are in.
7. **Follow the page** as a reader would, on a Linux desktop that isn't WSL (P5) and on Windows, with the released extension and nothing else of ours. Whatever goes wrong is fixed in the page or in the code.

**Not in this plan:**
- a bridge of our own. An existing one is enough unless step 1 shows otherwise;
- macOS. We have no reader set up there, and the page says so;
- TF-M. The article shows the same applet running in it, on the nRF54L15.

**Done when:**
- someone who has never seen the project can follow the page on Linux or on Windows, from installing the extension to stopping in the applet;
- the card says what it's waiting for;
- the released extension runs the example as it is on `main`.

## 3. Decisions

| ID | Question | Options | Recommendation |
|---|---|---|---|
| P1 | Which bridge the page uses | (a) token2-fido-bridge, if step 1 finds nothing against it; (b) fido2-hid-bridge, which is known to work; (c) our own, listening on vpcd's port in place of the reader, so that pcscd, vpcd and a separate bridge all go | (a), with (b) to fall back on. It's one package to install and to remove. (c) is the simplest for the reader, but it's code to maintain. It's worth another look if neither bridge lets the browser wait long enough |
| P2 | *Debug Card* while *Run Card* runs | (a) ask, then stop the running card and start the new one; (b) only the clearer message of step 2 | (a). It's a small change, and it's what someone does by default: run first, then debug |
| P3 | Where the page goes | (a) a page of its own in the guide, "A passkey in your debugger", after the chapters; (b) a section of chapter 7 or 9; (c) the FIDO2 example's README | (a). An article can link to it, and it can be followed without the chapters |
| P4 | When the extension is released | (a) in this plan, before the page is announced; (b) separately | (a). The page tells readers to install it, and the published one is older than the example |
| P5 | The Linux desktop for step 7 | (a) a virtual machine with Ubuntu's desktop; (b) a real computer or a volunteer; (c) WSL only | (a). WSL needed a kernel module built by hand and a permission set by hand, neither of which a reader should need, so it can't show that the page is right. (b) would be better still, if there's one at hand |

**Decided (user, 2026-12-23):** all five as recommended.

## 4. The bridges compared

Tried on 2026-12-23 in the same WSL setup, with token2-fido-bridge at `aa7bebc`, built from its source after reading it (nothing found against it), and fido2-hid-bridge at `1f3cad6`. A card that pauses inside makeCredential stood in for the breakpoint, and a local page registered without a PIN.

| Pause in the card | token2-fido-bridge | fido2-hid-bridge | token2-fido-bridge with keepalives |
|---|---|---|---|
| Chromium 159 | registers after 15 s; fails at 20 s | registers after 2 s; fails with 25 s | registers after 30 s and after 120 s |
| Firefox 162 (headless) | registers after 1 s; fails at 2 s | not tried | registers after 25 s |

- The bridges cause the limit. Chromium gives up on a USB key after 20 seconds of silence, and Firefox after 2. CTAP has a keepalive message for a key that is still working, but neither bridge sends it. A change to token2-fido-bridge's `handle_cbor` sends one every 100 ms while the card works. It adds 24 lines in two files, and was sent to Token2 on 2026-12-24 as [pull request 18](https://github.com/token2/token2-fido-bridge/pull/18).
- After a timeout, the same card registers again at once in a new browser, and in the same tab (step 7).
- A card started while pcscd sleeps waits, and gets connected within 4 seconds once token2-fido-bridge starts. That bridge polls the readers, so pcscd stays awake while it runs.
- The package installs and removes cleanly on Ubuntu 26.04 (step 7).
- An applet that answers `CtapNotAllowed` leaves Chromium waiting. `CtapKeyStoreFull` makes it say at once that the key is full, so the page's change to the applet uses that.

**P1, open again:** the page works with token2-fido-bridge as it is, but only in Chromium, with 20 seconds at a breakpoint. The keepalive change is with its maintainers. Once it's released, the page no longer needs its browser limits. If they decline it, we should look at (c) again.

## 5. Progress

Steps 1 to 6 are done, except for P1's open question. The offer to stop a running card was first checked against a stand-in for VS Code's API.

For step 6, the 0.4.0 package was tried on 2026-12-24 in VS Code 1.151 on Windows, in a profile of its own and without the repository. The setup worked, and *Run Card* and *Debug Card* each stopped the other's card after asking.

**Step 7, Linux (2026-12-24).** Followed twice on a freshly installed Ubuntu 26.04.1 desktop in a virtual machine, with Chromium 159 (snap), VS Code 1.151.1, the bridge's package 0.1.3 and the released 0.4.0. The first time showed what was wrong, and the second used the corrected page. The section that changes the key was only followed the first time. The rest works as the page says: the PIN, registering, signing in, the breakpoint, trying again after a timeout, and cleaning up. The services also come back after a restart. The problems were:

- Chromium's snap couldn't use the key, because the bridge's package gives access only to Firefox's snap. The page now has a command that adds a rule for Chromium.
- Firefox's snap finds the key only if the card was in the reader before Firefox started. Chromium's doesn't mind. The page's table now says what to do.
- Three things on the way weren't on the page: Git isn't installed on a new Ubuntu, VS Code keeps the extension off until the folder is trusted, and the offer to set up the toolchain hides after a few seconds.
- Chromium's suggestion to use a passkey covers part of webauthn.io's **Register** button. Clicking it with a new key ends in "Your device can't be used with this site".

Google Chrome wasn't tried.

**Still open:** following the page on Windows.
