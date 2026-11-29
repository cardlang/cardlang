# WP14 — The device vault: an applet for the normal world of a TrustZone-M device

Planned 2026-11-29, at the user's request. FIDO2 and PIV are smart-card applets. On a TrustZone-M microcontroller (VM10), the caller of an applet is the device's own firmware in the normal world, and what it wants is a service. It wants keys it can't read, counters it can't roll back, and commands it can't forge. The device vault is that service, written in CardLang. It's the example that shows what CardLang is for on a microcontroller, and it's the TF-M port's main test from the start.

It lives in `examples/device-vault/`, self-contained like the other examples: its sources, README, scenarios and independent check, and nothing outside the folder depends on it. The user expects that the vault and the TF-M work may later become a project of their own, outside this repository, so the folder must be able to move as it is.

## 1. Decisions

| # | Question | Decision |
|---|---|---|
| D1 | What the first version does | **Identity and signing; sealed storage; monotonic counters; signed commands** |
| D2 | Who may use it | **Provisioning, then use.** While unprovisioned, the setup operations work. A final *lock* ends that phase for good, and after it only the use operations work. There's no PIN, because the caller is the normal world |
| D3 | The message format | **CBOR maps,** as CTAP does: a command byte, then a map with small integer keys |
| D4 | One applet or several | **One applet** |

Binding: **raw** (BP-53), the binding a firmware caller uses. There's no ISO 7816 build.

## 2. What it does

### 2.1 Identity and signing

- **At installation,** `on_install` generates the device key, a persistent P-256 key, along with the sealing keys of §2.2. The key exists nowhere else, and nothing can export its private half (PLT-33).
- **getPublicKey** returns its uncompressed point.
- **makeCsr** returns a PKCS#10 certificate signing request, in DER, for the device key, with a subject common name the caller gives. It's signed with the device key (ECDSA with SHA-256). A provisioning station sends it to a CA and gets back the device certificate. The certificate is stored by the normal world, since it's public.
- **sign** signs a 32-byte digest with the device key and returns a DER signature, the form TLS stacks expect. This is the TLS client's handshake signature. Each signature increments a persistent signature counter, which getInfo reports.
- **attest** signs a server's nonce. It signs a message the applet builds: a fixed domain label, `CardLang device-vault attest v1`, then the nonce, then the signature counter. So an attestation can never be mistaken for a TLS signature over a digest a caller chose.

### 2.2 Sealed storage

- **seal** takes up to 1024 bytes of data and a counter number, and returns a blob that only this device can open. The blob is a header (a format byte, the counter number, and the counter's value at sealing time), a 12-byte random nonce, and the AES-256-GCM ciphertext of the data with its 16-byte tag. The header is the associated data, so it can't be changed without the tag failing.
- **The key** is a persistent `Aes256` key generated at installation, so its material never enters the applet's memory.
- **unseal** decrypts with `card.crypto.decrypt_aead`. A blob that doesn't authenticate is `BadBlob`. A blob whose counter value is below the counter's current value is refused as `RolledBack`. That's how the normal world retires old secrets: it raises the counter, and old blobs stop opening.
- **AES-GCM** comes from WP15, which adds it to the Base Profile before this step.

### 2.3 Monotonic counters

- Eight counters, numbered 0 to 7, each a `u32` that only goes up.
- **readCounter** returns a counter's value. **incrementCounter** adds one. **raiseCounter** sets a counter to a value if it's higher, and refuses otherwise.
- **Atomicity:** each change is one atomic persistent assignment, so a power cut leaves the old value or the new.
- **Use:** firmware version floors (anti-rollback), configuration generations, metering, and the version of sealed data (§2.2).

### 2.4 Signed commands

- **setBackendKey,** at provisioning, imports the backend's public key, a P-256 point, as a persistent key.
- **verifyCommand** takes a payload, a sequence number and a signature, and succeeds only if both checks pass:
  - the backend key's signature verifies over a message the applet builds: a domain label, `CardLang device-vault command v1`, then the device's public key, so a command is bound to one device, then the sequence number, then the payload;
  - the sequence number is above the last one accepted.
- **On success** it stores the sequence number and returns the SHA-256 digest of the payload. The normal world acts only on success, and can compare the digest with what it received. A compromised application can't forge a command, and can't replay one.

### 2.5 Provisioning, then use (D2)

| Phase | Operations |
|---|---|
| Always | getInfo, getPublicKey |
| Provisioning only | makeCsr, setBackendKey, lock |
| After lock only | sign, attest, seal, unseal, the three counter operations, verifyCommand |

- **lock** requires the backend key to be set, and then sets a persistent flag, in one atomic assignment. After it, the provisioning operations answer `Locked`, and before it, the use operations answer `NotProvisioned`.
- **makeCsr is provisioning-only,** because the certificate is issued once, at the factory.
- There's no unlock and no factory reset in this version. A reset that wipes the keys would itself need a signed command, which is a natural second version.

## 3. Messages

- **Requests:** a command byte, then optionally a CBOR map with small integer keys (D3), as CTAP does.
- **Responses:** a successful response is a CBOR map, and a failure is an application error, which the raw binding reports with its code (BP-53). The applet validates every map with `card.cbor.validate` before reading it, and refuses unknown keys, wrong types and wrong lengths.

| Code | Command | Request map | Response map |
|---|---|---|---|
| `01` | getInfo | — | 1: version text, 2: provisioned (bool), 3: signature count, 4: number of counters |
| `02` | getPublicKey | — | 1: 65-byte point |
| `03` | makeCsr | 1: common name (text, 1–64 bytes) | 1: the CSR (DER) |
| `04` | sign | 1: 32-byte digest | 1: DER signature |
| `05` | attest | 1: nonce (16–64 bytes) | 1: DER signature, 2: signature count signed |
| `10` | seal | 1: data (0–1024 bytes), 2: counter number | 1: blob |
| `11` | unseal | 1: blob | 1: data |
| `20` | readCounter | 1: counter number | 1: value |
| `21` | incrementCounter | 1: counter number | 1: new value |
| `22` | raiseCounter | 1: counter number, 2: value | 1: value |
| `30` | setBackendKey | 1: 65-byte point | — |
| `31` | lock | — | — |
| `32` | verifyCommand | 1: payload (0–1024 bytes), 2: sequence number, 3: DER signature | 1: payload digest |

**Errors**, one error set: `Malformed`, `UnsupportedCommand`, `NotProvisioned`, `Locked`, `NoBackendKey`, `BadCounter`, `CounterExhausted`, `NotHigher`, `BadBlob`, `RolledBack`, `BadSignature`, `Replayed` and `ResponseTooSmall`. Platform errors pass through as `CardError`s.

## 4. The check (`examples/device-vault/check.py`)

As for FIDO2 and PIV, an independent check runs a scripted session on every backend and checks every response with code of its own. None of the applet's logic is reused:
- a small CBOR codec of its own;
- `cryptography`, already a development dependency through python-fido2, to parse the CSR as X.509, verify its signature and the signatures of sign and attest, and build the backend's signed commands;
- the lifecycle: use operations before the lock, provisioning operations after it, and the lock without a backend key;
- counters going up, refusing to go down, and their limit;
- sealing and unsealing, with tampered blobs, blobs from another counter value, and a rolled-back blob after raising the counter;
- signed commands: valid, a wrong key, a wrong payload, a replayed or lower sequence number, a command signed for another device;
- malformed CBOR in each command;
- a power cut during each persistent change (the harness's `interrupt`), with the old state afterwards;
- `tests/run_checks.py` finds it on its own, as it finds every `examples/*/check.py`.

Scenarios: `basic.scenario`, a short provisioning-then-use session to run or debug from VS Code.

## 5. The steps

1. **The applet,** in the order of §2: identity and signing first (with the CSR's DER), then counters, then sealing, then signed commands and the lifecycle.
2. **The check** and the scenarios, growing with the applet.
3. **Measurement:** code, image, stack, persistent and session bytes, beside FIDO2 and PIV, for VM10's footprint report.
4. **The README,** in the style of the other examples: what the vault is for on a TrustZone-M device, its commands, its formats, and its test defaults.

Each step ends with `run_checks` passing on all three backends, and is committed on its own when the user asks.

## 6. Its place in VM10

VM10's step 7 runs the corpus and the example checks on QEMU through the `tfm` backend, and the device vault is the first applet it runs there. It's the vault, not FIDO2 or PIV, that the normal-world bridge is shaped for: the raw binding, from firmware.

## 7. Pressure on the profile, to note and not to solve here

- **A clock:** expiring tokens and time-based rate limits need trusted time. Counters stand in for now.
- **Building a CSR** by hand with DER calls works, but the OIDs and the structure are long. A profile helper, or a library of CardLang functions, may be worth having once a second applet needs it.
- **Identifying the caller:** TF-M can tell secure callers from normal-world ones, and the profile has no notion of a caller. Here the whole normal world is one caller.
