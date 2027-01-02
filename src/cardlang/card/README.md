# The virtual card

A virtual card runs one or more applets behind the ISO 7816 binding and talks APDUs, as a real card does. Each applet is a backend card from the harness, so any backend can run it. The Python VM is the default, and the C VM and the reference interpreter work too.

| Module | What it is |
|---|---|
| `apdu.py` | Command APDUs, parsed and built in all their cases, short and extended |
| `iso7816.py` | `VirtualCard`, the card's side of the ISO 7816 binding, from APDUs to the applets and back |
| `card.py` | Card files, and building the card one describes |
| `state.py` | State files, which keep a card's committed state across restarts |
| `vpcd.py` | The link to vsmartcard's virtual smart card reader, vpcd |

## Card files

A card file is a small JSON file that lists the applets and their AIDs:

```json
{
  "atr": "3B 88 80 01 43 61 72 64 4C 61 6E 67 19",
  "backend": "pyvm",
  "applets": [
    { "program": "fido2", "aid": "A0 00 00 06 47 2F 00 01" },
    { "program": "piv", "aid": "A0 00 00 03 08 00 00 10 00 01 00" }
  ]
}
```

A `program` is a program directory or a `.card` file, relative to the card file, and every applet is built for the ISO 7816 binding. `atr` and `backend` are optional, and so is `state`, which names a state file relative to the card file. This example is [`examples/security-key.json`](../../../examples/security-key.json), which puts both example applets on one card, like a real security key. Each example also has a card of its own, `virtual-card.json`.

From Python, a card is loaded, opened and powered on, and then takes APDUs:

```python
import os
from cardlang.card import card
c = card.load("examples/security-key.json")
c.seed(os.urandom(32))          # without it, every run draws the same "random" bytes
c.open("security-key.state")    # restore the state, or install the applets and save it
c.power_on()
response = c.transmit(bytes.fromhex("00A4040008A0000006472F0001"))   # SELECT the FIDO2 applet
```

`open()` without a file installs the applets and keeps nothing.

## Serving a card to a reader

`clc card` serves a card to [vsmartcard](https://github.com/frankmorgner/vsmartcard)'s virtual reader, *vpcd*. The operating system sees vpcd as an ordinary smart card reader, so any PC/SC software can talk to the card as it would to a real one.

```bash
uv run clc card examples/security-key.json
```

It builds the applets, restores or installs them, and connects to vpcd on `localhost`, at vpcd's default port of 35963. If the reader service restarts, it connects again, and while vpcd isn't there it waits. Ctrl+C or `quit` stops it.

Pressing Enter *taps* the card. It's taken out of the reader and put back a second later. If a command is running, the card answers it first. Some hosts want the card presented after they ask for it, as if it were tapped on a contactless reader, and Windows' WebAuthn is one of them. `remove` and `insert` take the card out and put it back in two steps. vpcd shows a card only while a card process is connected to it, so taking the card out closes the connection, and putting it back opens a new one.

In VS Code, the CardLang extension does the same from a card file. *Run Card* serves the card in a terminal, and *Debug Card* serves it with the debugger attached, so a breakpoint in an applet stops the card in the middle of a host's command.

| Option | What it does |
|---|---|
| `--port N`, `--host H` | Where vpcd listens |
| `--state FILE`, `--no-state` | Another state file than the card file's, or none |
| `--backend B` | Another backend than the card file's |
| `--seed HEX` | A fixed seed for the random generator, for tests. Without it, the generator is seeded from the operating system |
| `--trace` | Print each APDU and response and each card event, with the source line of any trap |

vpcd talks to the card process over a socket, in a small protocol. Each message, in either direction, is a 2-byte big-endian length followed by that many bytes. A one-byte message from vpcd is a control code: `00` power off, `01` power on, `02` reset, or `04` to ask for the ATR, which the card sends back. A longer message is a command APDU, and the card answers it with the response APDU.

### Setting up the reader

On **Linux**, install `pcscd` and `vsmartcard-vpcd` from the distribution. pcscd then offers two readers, `Virtual PCD 00 00` on port 35963 and `Virtual PCD 00 01` on 35964. The [*Virtual reader* workflow](../../../.github/workflows/virtual-reader.yml) shows a complete setup, with OpenSC. pcscd may stop when no program uses it, which closes vpcd's port too. It starts again when a program looks for a card, and then `clc card` connects.

Browsers on Linux look for security keys on USB only, not in card readers. They need a *bridge*, a service that presents the card as a USB key. To set one up, follow [CardLang in a desktop simulator](https://cardlang.github.io/cardlang/passkey/#on-linux) in the guide.

On **Windows**, install the driver from [vsmartcard's releases](https://github.com/frankmorgner/vsmartcard/releases) (`virtualsmartcard-win-x64.zip`). Read its install script before you run it. It imports the project's own certificate into the machine's *Trusted Root* and *Trusted Publishers* stores, and it may ask for Windows' test-signing mode, which weakens driver signing for the whole machine. Its uninstall script undoes the installation. The reader is `Virtual Smart Card Architecture Virtual PCD 0`, and its port is set in `C:\Windows\BixVReader.ini`, 35963 by default.

Windows differs in three ways. Windows keeps FIDO authenticators for its own WebAuthn service, so a program that isn't running as administrator gets "access denied" (`SCARD_E_NO_ACCESS`) when it sends a FIDO command to the card. Browsers reach the card through Windows itself, and with the FIDO2 example a passkey registers and signs in on webauthn.io. When Windows asks for the security key, press Enter in `clc card` to tap the card.

Windows also has PIV support of its own, which reads the card as soon as it appears, as the trace shows. It recognises the card as an *Identity Device (NIST SP 800-73 [PIV])* and reads its certificate, but `certutil -scinfo` finds no key container for the example's P-256 key (`NTE_BAD_KEYSET`), even when the card has a CHUID. OpenSC's PKCS#11 module signs with that key on Windows, as it does on Linux.

Run only one `clc card` per vpcd port, since the reader takes one card at a time. Windows' driver accepts a second connection without complaint, but never sends that card any commands, and on Linux a second connection isn't answered. When the reader stays quiet, `clc card` says that another card seems to be in it.

Python clients need pyscard, which `uv sync --group reader` installs. [`tests/reader_check.py`](../../../tests/reader_check.py) tries the path from reader to applet on any system. It skips the PIV part when OpenSC isn't installed, and the FIDO2 part when Windows refuses it, and says so in both cases.

## State files

With a state file, the card keeps its applets' committed state across restarts, so a registered FIDO2 credential or a PIV certificate is still there next time. The file holds the hash of each applet's compiled image, along with its committed persistent bytes and its persistent keys. The card saves the file whenever a command, a session start or an installation has changed something. It writes a new file and renames it over the old one, so a crash leaves either the old state or the new one, never a mix.

The file holds private keys in the clear. That's acceptable in a test, and it's the reason a virtual card must never hold a real secret.

A state file is refused when it doesn't fit the card, because the card has other applets, or because an applet's program has changed since and its persistent layout may have changed with it. Delete the file to start over. Only the Python VM saves its state. The C VM is reference code for microcontrollers, whose persistent storage is the device's own, so a card on the C VM runs with `--no-state`.

## Randomness

Each applet's random generator starts from a fixed seed, which the scenarios rely on. `seed()` reseeds the applets, each from the given bytes and its AID. A card used by real clients has to be seeded from the operating system. Otherwise each run draws the same bytes, and a restarted card repeats what it drew before.

## What the card does

In the ISO 7816 binding, the Base Profile leaves several jobs to the platform, and the card takes them on. SELECT by AID (`00 A4 04 xx`) runs the applet's `on_select` and deselects the applet selected before, which ends that applet's session (BP-50a, BP-55). With `P2` = `0C`, the response carries no data.

With command chaining (CLA bit `10`), the card collects the parts, answers each with `9000`, and runs `command` once on the reassembled request (BP-48, BP-49). A long response goes out in parts, ending in `61xx` and fetched with GET RESPONSE, or in one piece when an extended Le allows it (BP-49). Outcomes become status words as BP-51 says.

Power on and reset start a session of every applet, and power off ends them (BP-56). A security reset ends every session and leaves the card off.

## The card's own choices

Where the profile leaves a choice to the platform, the card makes these:

| Choice | The card's answer |
|---|---|
| The ATR | `3B 88 80 01 43 61 72 64 4C 61 6E 67 19`, which is T=1 with `CardLang` as its historical bytes. A card file can set another. A bare T=1 ATR won't do. `3B 80 80 01 01`, for one, belongs to a real product, and OpenSC takes a card with it for a PIVKEY token, which it treats as having no EC keys |
| Requests and responses | Up to 4096 bytes each, more than the profile's 1280 (BP-48). A longer request gets `6700` |
| AIDs | A SELECT matches the applet whose AID starts with the given bytes, as PIV clients select with `A0 00 00 03 08`. No applet's AID may start with another's |
| SELECT of an unknown AID | `6A82`, and the applet selected before stays selected |
| A failed `on_select` | Its outcome's status word, and no applet is selected |
| A command with no applet selected | `6985` |
| A chain broken off by another command | `6883`, and the chain is dropped |
| GET RESPONSE with nothing to send | `6985` |
| GET RESPONSE with class `80` | Taken while a response waits to be fetched, as FIDO readers send it with CTAP's class; otherwise `80 C0` goes to the applet |
| Logical channels | Only the basic channel. Another channel, or MANAGE CHANNEL, gets `6881` |
| A malformed APDU | `6700` |

## Checks

[`tests/card_check.py`](../../../tests/card_check.py) starts with APDU parsing, then tries the transport on two copies of a small echo applet (`tests/testdata/echo/`). It checks that state files keep the echo applet's persistent counter and key across a restart, and a FIDO2 credential too, which still signs in with a valid signature. A changed program or a different set of applets refuses the old state. It tries the link to vpcd against a stand-in for vpcd, covering the protocol, reconnecting, waiting while vpcd is away, and `clc card` running as a process of its own. Finally it replays the FIDO2 and PIV example checks through the card, sending each request to the security key as APDUs, once as short APDUs with chaining and GET RESPONSE, and once as extended APDUs.

[`tests/fido2_client_check.py`](../../../tests/fido2_client_check.py) puts the FIDO2 applet in front of an independent client, Yubico's python-fido2. Its client registers and authenticates through the card, with and without a PIN, and its server verifies the result.

[`tests/reader_check.py`](../../../tests/reader_check.py) runs the security key behind a real reader stack, vpcd with the system's PC/SC service. It needs a machine set up for it, so `run_checks` leaves it out, and the *Virtual reader* workflow runs it on Linux. It starts `clc card` itself. python-fido2 then registers a WebAuthn credential over PC/SC, OpenSC recognises the PIV card and loads a certificate, and `pkcs11-tool` signs with the PIN. After `clc card` restarts, the credential and the key both still work, restored from the state file.
