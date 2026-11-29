# The virtual card

A virtual card runs one or more applets behind the ISO 7816 binding and talks APDUs, as a real card does. Each applet is a backend card from the harness, so any backend can run it: the Python VM by default, the C VM, or the reference interpreter.

| Module | What it is |
|---|---|
| `apdu.py` | Command APDUs: parsing and building every case, short and extended |
| `iso7816.py` | `VirtualCard`: the card's side of the ISO 7816 binding, from APDUs to the applets and back |
| `card.py` | Card files, and building the card one describes |
| `state.py` | State files: a card's committed state, kept across restarts |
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

A `program` is a program directory or a `.card` file, relative to the card file, and every applet is built for the ISO 7816 binding. `atr` and `backend` are optional, and so is `state`, which names a state file relative to the card file. That example is [`examples/security-key.json`](../../../examples/security-key.json), which carries both example applets, like a real security key. Each example also has a card of its own, `virtual-card.json`.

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

`clc card` serves a card to [vsmartcard](https://github.com/frankmorgner/vsmartcard)'s virtual reader, *vpcd*. The operating system sees vpcd as an ordinary smart card reader, so any PC/SC software can talk to the card, as it would to a real one:

```bash
uv run clc card examples/security-key.json
```

It builds the applets, restores or installs them, and connects to vpcd on `localhost`, port 35963, its default. It reconnects whenever the reader service restarts, and waits while vpcd isn't there. Ctrl+C or `quit` stops it.

While it runs, **Enter taps the card**: it's taken out of the reader and put back a second later. vpcd shows a card exactly while a card process is connected, so taking it out closes the connection and putting it back opens a new one. A host that wants the card presented after it asks needs this, as Windows' WebAuthn does with a security key, as if the card were tapped on an NFC reader. `remove` and `insert` hold the card out and bring it back.

Its options:

| Option | What it does |
|---|---|
| `--port N`, `--host H` | Where vpcd listens |
| `--state FILE`, `--no-state` | Another state file than the card file's, or none |
| `--backend B` | Another backend than the card file's |
| `--seed HEX` | A fixed seed for the random generator, for tests. Without it, the generator is seeded from the operating system |
| `--trace` | Print every APDU, every response and every card event, with the source line of any trap |

### Setting up the reader

**Linux.** Install `pcscd` and `vsmartcard-vpcd` from the distribution. pcscd then offers two readers, `Virtual PCD 00 00` on port 35963 and `Virtual PCD 00 01` on 35964. The [*Virtual reader* workflow](../../../.github/workflows/virtual-reader.yml) shows a complete setup, with OpenSC.

**Windows.** Install the driver from [vsmartcard's releases](https://github.com/frankmorgner/vsmartcard/releases) (`virtualsmartcard-win-x64.zip`). Read its install script before running it. It imports the project's own certificate into the machine's *Trusted Root* and *Trusted Publishers* stores, and it may ask for Windows' test-signing mode, which weakens driver signing for the whole machine. Its uninstall script undoes the installation. The reader is `Virtual Smart Card Architecture Virtual PCD 0`, and its port is set in `C:\Windows\BixVReader.ini`, 35963 by default.

Two things are different on Windows:
- **FIDO2.** Windows keeps FIDO authenticators for its own WebAuthn service. A program that isn't running as administrator gets "access denied" (`SCARD_E_NO_ACCESS`) when it sends a FIDO command to the card. Browsers reach the card through Windows itself: a passkey registers and signs in on webauthn.io with the FIDO2 example. When Windows asks for the security key, press Enter in `clc card` to tap the card.
- **PIV.** Windows has PIV support of its own, which reads the card as soon as it appears: the trace shows its SELECT and GET DATA commands. It recognises the card as an *Identity Device (NIST SP 800-73 [PIV])* and reads its certificate. But `certutil -scinfo` finds no key container for the example's P-256 key (`NTE_BAD_KEYSET`), even with a CHUID on the card. OpenSC's PKCS#11 module signs with that key on Windows as on Linux.
- **One card per reader.** Run one `clc card` per vpcd port. Windows' driver accepts a second connection without an error, but the second card gets no commands.

**Python clients** need pyscard: `uv sync --group reader`. [`tests/reader_check.py`](../../../tests/reader_check.py) drives the whole path on any system. It skips the PIV part without OpenSC, and the FIDO2 part where Windows refuses it, and says so.

vpcd speaks a small protocol over its socket. Every message, both ways, is a 2-byte big-endian length followed by that many bytes. A one-byte message from vpcd is a control code: `00` power off, `01` power on, `02` reset, or `04` for the ATR, which the card sends back. Anything longer is a command APDU, answered with the response APDU.

## State files

With a state file, the card keeps its applets' committed state across restarts, so a registered FIDO2 credential or a PIV certificate is still there the next time. The file holds, for each applet, the hash of its compiled image, its committed persistent bytes and its persistent keys. The card saves it after every command, session start or installation that changed anything. It writes a new file and renames it over the old one, so a crash leaves one whole state or the other.

The file holds private keys in the clear. That's fine for testing, and it's why a virtual card must never hold a real secret.

A state file is refused when it doesn't fit the card: when the card has other applets, or when an applet's program has changed since, because its persistent layout may have changed with it. Delete the file to start over. For now only the Python VM can save its state.

## Randomness

Each applet's random generator starts from a fixed seed, as the scenarios need. `seed()` reseeds every applet, each from the given bytes and its AID. A card used by real clients must be seeded from the operating system, or every run draws the same bytes, and a restarted card repeats what it drew before.

## What the card does

The Base Profile gives the platform these jobs in the ISO 7816 binding, and the card does them:
- **SELECT by AID** (`00 A4 04 xx`) runs the applet's `on_select` and deselects the applet selected before, which ends its session (BP-50a, BP-55). With `P2` = `0C`, the response has no data.
- **Command chaining** (CLA bit `10`): the parts are collected, each answered with `9000`, and `command` runs once on the whole request (BP-48, BP-49).
- **Long responses** go out in parts, the first ones ending in `61xx` and fetched with GET RESPONSE, or all at once when an extended Le allows it (BP-49).
- **Outcomes** become status words as BP-51 says.
- **Power on and reset** start a session of every applet, and **power off** ends them (BP-56). A security reset ends every session and leaves the card off.

## The card's own choices

Where the profile leaves a choice to the platform, the card makes these:

| Choice | The card's answer |
|---|---|
| The ATR | `3B 88 80 01 43 61 72 64 4C 61 6E 67 19`: T=1, with `CardLang` as its historical bytes. A card file can set another. A bare T=1 ATR won't do: `3B 80 80 01 01`, for one, is a real product's, and OpenSC takes a card with it for a PIVKEY token, which it treats as having no EC keys |
| Requests and responses | Up to 4096 bytes each, above the profile's 1280 (BP-48). A longer request gets `6700` |
| AIDs | A SELECT matches the applet whose AID starts with the given bytes, as PIV clients select with `A0 00 00 03 08`. No applet's AID may start with another's |
| SELECT of an unknown AID | `6A82`, and the applet selected before stays selected |
| A failed `on_select` | Its outcome's status word, and no applet is selected |
| A command with no applet selected | `6985` |
| A chain broken off by another command | `6883`, and the chain is dropped |
| GET RESPONSE with nothing to send | `6985` |
| Logical channels | Only the basic channel. Another channel, or MANAGE CHANNEL, gets `6881` |
| A malformed APDU | `6700` |

## Checks

[`tests/card_check.py`](../../../tests/card_check.py) checks APDU parsing, then the transport on two copies of a small echo applet (`tests/testdata/echo/`). It checks state files: the echo applet's persistent counter and key survive a restart, as does a FIDO2 credential, which still signs in with a valid signature. A changed program or another set of applets refuses the old state. [`tests/fido2_client_check.py`](../../../tests/fido2_client_check.py) puts the FIDO2 applet in front of an independent client, Yubico's python-fido2. Its client registers and authenticates through the card, and its server verifies the result, with and without a PIN. `card_check.py` also checks the link to vpcd against a stand-in for it: the protocol, reconnecting, waiting while vpcd is away, and `clc card` as a process of its own. Then it replays the FIDO2 and PIV example checks through the card: every request they make goes to the security key as APDUs, once as short APDUs with chaining and GET RESPONSE, and once as extended APDUs.

[`tests/reader_check.py`](../../../tests/reader_check.py) runs the security key behind a real reader stack: vpcd and the system's PC/SC service. It needs a machine set up for it, so `run_checks` leaves it out, and the *Virtual reader* workflow runs it on Linux. It starts `clc card` itself, then has python-fido2 register a WebAuthn credential over PC/SC. OpenSC recognises the PIV card and loads a certificate, and `pkcs11-tool` signs with the PIN. After a restart of `clc card`, both the credential and the key still work, from the state file.
