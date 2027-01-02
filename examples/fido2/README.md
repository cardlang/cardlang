# FIDO2 authenticator

A FIDO2 authenticator for CTAP 2.0 over NFC, written in CardLang against the Base Profile and its ISO 7816 binding. It is an example of a real protocol applet. It is not a certified authenticator, and its AAGUID, `CardLangExample1`, is a placeholder.

## What it implements

- **The commands:**
  - `authenticatorGetInfo`, built at runtime so that `clientPin` reflects whether a PIN is set;
  - `authenticatorMakeCredential`, with ES256 (P-256) and packed self-attestation: the new credential's own key signs the registration, with no certificate;
  - `authenticatorGetAssertion`, with a signature counter, and without an allowList for discoverable credentials, newest first;
  - `authenticatorGetNextAssertion`, for the others. There's no 30-second limit, since the platform has no clock; any other command, or a power-off, ends the list;
  - `authenticatorClientPIN`: `getPINRetries`, `getKeyAgreement`, `setPIN`, `changePIN` and `getPinToken`;
  - `authenticatorReset`.
- **PIN/UV auth protocols two and one,** with PIN-based user verification in `makeCredential` and `getAssertion`.
- **Non-resident credentials.** The credential ID is a nonce and a MAC, and the credential's private key is derived from it, so nothing is stored per credential.
- **The credProtect extension** (CTAP 2.1), levels 1 to 3. The level is part of the credential ID, under its MAC; a level-3 credential is found only with user verification.
- **The hmac-secret extension** (CTAP 2.1), which browsers offer as WebAuthn's `prf`: a secret per credential and salt, `HMAC-SHA-256(CredRandom, salt)`, encrypted for the platform with either PIN protocol. Every credential has its CredRandom, derived like its key, one with user verification and one without, so nothing is stored for it; reset ends them with the credentials.
- **Discoverable (resident) credentials:** `rk: true` keeps the credential in one of 16 slots, with the user's ID (at most 64 bytes) and their name and display name, cut to 64 bytes. A new credential for the same website and user ID takes the old one's slot; with every slot taken, `makeCredential` answers `CTAP2_ERR_KEY_STORE_FULL`. `authenticatorReset` empties the slots. An assertion gives the user's ID, and their name and display name only with the PIN and more than one account.
- **SELECT** returns the version string, `FIDO_2_0`.

**Left out:**
- attestation with a certificate (*basic* attestation), which would need an attestation key and its certificate chain;
- CTAP 2.1 additions, such as credential management and `authenticatorSelection`;
- CTAP1/U2F;
- transports other than NFC (ISO 7816). On NFC every command counts as user present (BP-54).

**Limits worth knowing:**
- The signature counter is checked arithmetic. At 2^32 it traps, and every later assertion fails.
- The PIN token is kept in `session` state, as bytes as well as a key. It is cleared at power-on and reset, but sits in application memory between commands.

## Against real host software

Behind a virtual smart card reader, the applet works with real FIDO2 clients. Yubico's python-fido2 registers a WebAuthn credential over PC/SC and authenticates with it, and its own server verifies both steps. On Windows, a browser registers a passkey on webauthn.io and signs in with it, going through Windows' WebAuthn. The checks do the same in `tests/fido2_client_check.py` and `tests/reader_check.py`. On Linux, Chromium registers and signs in too, through a bridge that presents the card as a USB key. To try it in your own browser, follow [CardLang in a desktop simulator](https://cardlang.github.io/cardlang/passkey/) in the guide. To serve the applet to a reader yourself, see `clc card` in `src/cardlang/card/README.md`.

## Against FIDO's conformance tools

The FIDO Alliance's conformance tools (version 1.9.3.5, the *CTAP2.0 Authenticator Tests*) test the applet behind the same virtual reader, over NFC. They need a metadata statement, which `metadata-statement.json` gives, and on Windows they must run as administrator, since Windows keeps FIDO commands over PC/SC for its own WebAuthn service. With the *full feature profile* (clientPIN, hmac-secret and discoverable credentials), 119 tests pass, among them packed self-attestation, discoverable credentials with getNextAssertion, credProtect and all seven of hmac-secret's. One fails without reaching the applet: Windows refuses the tools' first SELECT of the run with *the smart card has been reset*; the same test passed in an earlier run. The tools skip 38 more, for HID and BLE, built-in user verification, attestation certificates and displays. Some of their tests unplug and plug in the authenticator, which `clc card` does when Enter is pressed. The tools fetch long answers with GET RESPONSE in CTAP's class, `80 C0`, which the virtual card takes while an answer waits.

## Files

In the order of `cardlang.json`:

| File | Contents |
|---|---|
| `constants.card` | Constants, the error set, persistent and session state, the AAGUID and `getInfo`'s fixed parts |
| `cbor.card` | Reading and writing the CTAP CBOR structures, using `card.cbor` |
| `credentials.card` | Non-resident credentials: making and checking credential IDs, and deriving their keys |
| `residents.card` | Discoverable credentials: their slots, keeping them, and emptying them at reset |
| `pin.card` | The PIN/UV auth protocols: the token, the shared secret, and the checks of `pinUvAuthParam` |
| `pin-store.card` | The PIN itself: its counters, its checks, and storing a new one |
| `client-pin.card` | `authenticatorClientPIN` and its subcommands |
| `ctap.card` | The dispatch between the CTAP commands, `authenticatorGetInfo` and `authenticatorReset` |
| `extensions.card` | makeCredential's extensions: credProtect and hmac-secret |
| `attestation.card` | makeCredential's packed self-attestation |
| `make-credential.card` | `authenticatorMakeCredential` |
| `get-assertion.card` | `authenticatorGetAssertion` |
| `hmac-secret.card` | getAssertion's hmac-secret extension: the salts, CredRandom and the outputs |
| `discoverable.card` | getAssertion without an allowList, and authenticatorGetNextAssertion |
| `iso7816-entry.card` | The ISO 7816 entry point: SELECT, and CTAP errors turned into status words. It is the only binding-specific file |

`getinfo.scenario` is a short session to run or debug: SELECT, `getInfo`, `reset`, a malformed `makeCredential`, and an unknown instruction.

## Checking, building and running

From the repository root, in the uv environment:

```bash
uv run clc check examples/fido2
uv run clc build examples/fido2
uv run clc run examples/fido2/getinfo.scenario --backend pyvm
uv run python -I examples/fido2/check.py . --backend interp
```

- `build` writes the image to `examples/fido2/build/fido2.clvm`.
- `run` accepts `--backend interp`, `pyvm` or `cvm`, the C VM, once it is built (`ports/host/README.md`).
- In VS Code, with the CardLang extension, open `getinfo.scenario` and use **CardLang: Run Scenario**, or **CardLang: Debug Scenario** to step through the applet.

## The independent check

`check.py` runs a full CTAP session, 59 checks in all, and checks every response with code of its own, without reusing any of the applet's logic. It has a CBOR codec, a DER parser, and a host-side implementation of both PIN protocols: key agreement, both KDFs, both encryption forms and both tag lengths. ECDSA verification uses the interpreter's test crypto. It covers:
- `getInfo`, and the authData and COSE key from `makeCredential`;
- assertions whose signatures verify, with an increasing counter;
- rejecting another RP's credential, a tampered credential ID, an unsupported algorithm, `rk`, a missing parameter, non-canonical CBOR, and unknown commands;
- `reset`, which invalidates credentials and restarts the counter;
- credentials surviving a security reset;
- for each PIN protocol: setting and changing the PIN, getting a token, PIN-based UV, retries and blocking.

`tests/run_checks.py` runs it on all four backends, together with the scenario.
