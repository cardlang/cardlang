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

## 8. Progress

**Steps 1 to 4 built 2026-11-29**, in `examples/device-vault/`, as §2 and §3 describe.
- **The applet:** seven files, 33 functions. The CSR's DER is built in a local buffer with `card.der` and signed with `card.crypto.sign`. A signed command is verified with a multi-part `begin_verify`, so the message (label, device key, sequence number, payload) is never copied into one buffer, and the backend's DER signature is turned into `r ‖ s` with `card.tlv.head`. Sealing uses AES-256-GCM from WP15, with the blob's 6-byte header as the associated data. The rollback check runs after the tag verifies, so a forged header answers `BadBlob`, never `RolledBack`.
- **Single persistent writes stand on their own,** without a transaction, since each is atomic (STA-11). At first each was wrapped in a transaction of its own, because the harness's power cut could only interrupt a transaction's commit: a cut armed before a command with no transaction leaked into the next command that had one. The user pointed out that this was the harness's fault, not the applet's, and the hook now cuts any commit (2026-11-30):
  - a commit is a transaction's commit, or an atomic persistent write or persistent key change outside a transaction, on all three backends (the interpreter checks before each write whether its target is persistent; the HALs count at `update_end` and at key changes);
  - `interrupt during-commit n` cuts the `n`-th commit from now, so a test can cut the power between two writes;
  - `run-035-interrupted-atomic-writes` checks it, and the guide's chapter 6 now cuts the third commit of a PIN change, and shows how removing the transaction breaks the vault by cutting the fourth.
- **The check:** `check.py`, 99 checks, with its own CBOR codec and `cryptography` for the CSR (as X.509), the signatures and the backend's commands. Every power cut leaves the old state. It passes on interp, pyvm and cvm. One test was flaky at first: a padded DER signature is 73 bytes when the original is already 72, which is `Malformed` rather than `BadSignature`, so the test now picks a shorter signature, and a separate test covers 73 bytes.
- **`basic.scenario`** passes on all three backends.
- **The README,** and the device vault in the repository's README and in `examples/README.md`.

**Measurement** (`clc build --json`, bytecode version 1):

| Applet | Image | Code | Constants | Stack need | Persistent | Session | Functions | Natives used |
|---|---|---|---|---|---|---|---|---|
| FIDO2 | 18,791 | 6,761 | 149 | 842 | 22 | 33 | 35 | 22 |
| PIV | 12,093 | 4,104 | 97 | 344 | 10,002 | 20 | 27 | 13 |
| Device vault | 14,021 | 4,647 | 126 | 545 | 42 | 0 | 33 | 23 |

The vault's stack need is mostly the CSR: `make_csr` holds the 176-byte `CertificationRequestInfo`, the raw and the DER signature at once. Its persistent state is the flags, the signature count, the eight counters and the last sequence number; the keys are in the platform's key store, outside the applet's globals.

**Measured boot and attested reads, 2026-12-05.** Added after a study of NXP's SE05x applet (`devel/notes/nxp-se05x-applet.md`), which has both.
- **PCRs:** four, in `pcrs.card`, as session state. `extendPcr` (`41`) makes a PCR the SHA-256 of its value and a 32-byte measurement; `readPcr` (`40`) reads one. They start at zero with each session, so they say what booted only if the platform starts a session at boot and at no other time; the README says so.
- **Attested reads:** `readCounter` and `readPcr` take an optional nonce of 16 to 64 bytes, and then answer with a signature by the device key over a message with its own label, `CardLang device-vault read v1`, and the signature count it used.
- **Sealing to PCRs:** `seal` takes an optional selection of PCRs. The blob carries the digest of their values, and `unseal` answers `PcrMismatch` before decrypting if they changed. Every blob has one byte more, for the selection; blobs from before don't open, which is allowed before a release.
- **New errors** `BadPcr` (14) and `PcrMismatch` (15); `getInfo` gives the number of PCRs.
- **The checks:** `check.py` has 139 checks, up from 99, on all four backends, and the scenario has a PCR and a seal to it. On TF-M both firmwares pass all of their checks, the suite running the vault's check in the partition.
- **The image:** 18,191 bytes, 6,173 of code; stack 588, persistent 42, session 128. In the firmware, without debug information, 6,958 bytes.
