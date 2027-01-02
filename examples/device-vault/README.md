# Device vault

The device vault keeps the secrets of a connected device, such as a sensor or an irrigation controller, and does the work that needs them. It's written in CardLang against the Base Profile and its raw binding.

It's meant for a microcontroller with TrustZone-M, which divides the chip into a normal world and a secure world. The device's firmware runs in the normal world, and calls the vault, which runs in the secure world. The firmware can use the device's private key through the vault, but never read it. It can have secrets wrapped with a key that only this device has. The vault also has counters that only go up and a record of what booted, and it checks that a command really comes from the *backend*, the server that manages the device.

Malware in the firmware can ask the vault to sign, as the firmware could, but it can't take the key away. Nor can it open another device's sealed data, set a counter back, open data that was sealed to a different boot, or replay a command it has seen.

The guide's page [CardLang on TF-M](https://cardlang.github.io/cardlang/vault-shell/) lets you try all this in your browser, on an emulated microcontroller.

## What it does

- **Identity.** At installation the vault generates a P-256 key, the device key. Its private half never leaves the vault. The firmware can get the public key and a PKCS#10 certificate signing request for it, ask for signatures over 32-byte digests (the signature a TLS client makes during its handshake), and attest to a server's nonce. An attestation signs a fixed label, the nonce and the signature count, so it can never pass for a TLS signature. Every signature is counted.
- **Sealed storage.** Up to 1024 bytes of data go in, and a blob only this vault can open comes out. The firmware keeps the blob wherever it likes. Each blob is tied to one of the counters. When the firmware raises that counter, for example after an update, the vault no longer opens the blobs sealed before. A blob can also be sealed to the values of some of the PCRs, and then opens only while they have those values, after the same boot.
- **Monotonic counters.** Eight `u32` counters that only go up, for firmware version floors, configuration generations or metering. A power cut leaves a counter at its old value or its new one.
- **Measured boot.** Four platform configuration registers (PCRs), each a SHA-256 value. Each boot stage measures the next one and extends a PCR with the measurement: the PCR's new value is the SHA-256 of its old value and the measurement, so it records every measurement, in order, and can't be set to a value of the caller's choosing.
- **Attested reads.** A counter or a PCR can be read with a nonce, and the vault then signs the value with the device key, so a server can check a device's firmware version floor or what it booted.
- **Signed commands.** The backend's public key is set at provisioning. A command signed with the backend's private key, for this device, with a sequence number above the last one accepted, passes. Anything else fails. The firmware acts on a command only after the vault has accepted it.

**Provisioning, then use.** A new vault is in its provisioning phase: the factory makes the CSR, sets the backend's key, and then locks the vault. The lock is for good. After it, the provisioning commands answer `Locked`, and before it, the commands for normal use answer `NotProvisioned`. There's no PIN, since the caller is the firmware itself.

**PCRs and boot.** The PCRs are session state: they start at zero when a session starts. They record what booted only if a session starts at boot and at no other time, that is, if the secure side opens the vault's session when the device starts, and the normal world can't open one. On a platform where the normal world can start a new session, a compromised normal world can start from zero and replay the measurements of a good boot. The vault can't tell the difference, so this is up to the platform. The TF-M port does it when the build names the vault in `CARDLANG_TFM_BOOT_SESSIONS` (`ports/tfm/README.md`).

**Left out:** an unlock or a factory reset (which would itself need a signed command), trusted time, and telling one normal-world caller from another.

## Messages

A request is a command byte, then a CBOR map with small integer keys, as CTAP does. A request with no parameters may leave the map out. A successful response is a CBOR map, and a failure is one of the applet's errors, which the raw binding reports with its code.

| Code | Command | Request | Response |
|---|---|---|---|
| `01` | getInfo | — | 1: version (text), 2: locked, 3: signature count, 4: number of counters, 5: number of PCRs |
| `02` | getPublicKey | — | 1: the 65-byte point |
| `03` | makeCsr | 1: common name (text, 1–64 bytes) | 1: the request, in DER |
| `04` | sign | 1: a 32-byte digest | 1: the signature, in DER |
| `05` | attest | 1: a nonce of 16–64 bytes | 1: the signature, in DER, 2: the signature count it signs |
| `10` | seal | 1: data (0–1024 bytes), 2: counter, 3: PCR selection (optional) | 1: the blob |
| `11` | unseal | 1: a blob | 1: the data |
| `20` | readCounter | 1: counter, 2: nonce of 16–64 bytes (optional) | 1: its value; with a nonce, also 2: the signature, in DER, 3: the signature count it signs |
| `21` | incrementCounter | 1: counter | 1: its new value |
| `22` | raiseCounter | 1: counter, 2: value | 1: the value |
| `30` | setBackendKey | 1: the backend's 65-byte point | — |
| `31` | lock | — | — |
| `32` | verifyCommand | 1: payload (0–1024 bytes), 2: sequence number, 3: the signature, in DER | 1: the payload's SHA-256 |
| `40` | readPcr | 1: PCR, 2: nonce of 16–64 bytes (optional) | 1: its value; with a nonce, also 2: the signature, in DER, 3: the signature count it signs |
| `41` | extendPcr | 1: PCR, 2: a 32-byte measurement | 1: its new value |

A PCR selection is a number from 0 to 15 whose bit *k* selects PCR *k*; 0 selects none. getInfo and getPublicKey work in both phases. makeCsr, setBackendKey and lock work only before the lock, and the rest only after it.

**The errors** are `Malformed` (1), `UnsupportedCommand`, `NotProvisioned`, `Locked`, `NoBackendKey`, `BadCounter`, `CounterExhausted`, `NotHigher`, `BadBlob`, `RolledBack`, `BadSignature`, `Replayed`, `ResponseTooSmall`, `BadPcr` and `PcrMismatch` (15), numbered in that order. Every map is validated before it's read: an unknown key, a repeated key, a wrong type, a wrong length or bytes after the map are all `Malformed`.

**What gets signed:**
- **an attestation:** `CardLang device-vault attest v1`, the nonce, then the signature count as four big-endian bytes;
- **an attested read:** `CardLang device-vault read v1`, a byte for what was read (`01` a counter, `02` a PCR), its number as one byte, its value (a counter's as four big-endian bytes, a PCR's 32 bytes), the nonce, then the signature count as four big-endian bytes;
- **a command:** `CardLang device-vault command v1`, the device's 65-byte public key, the sequence number as four big-endian bytes, then the payload. Including the public key ties a command to one device.

**A sealed blob** is 35 bytes longer than its data, or 67 when it is sealed to PCRs:

| Bytes | Contents |
|---|---|
| 1 | The format, `01` |
| 1 | The counter's number |
| 4 | The counter's value when the data was sealed, big-endian |
| 1 | The PCR selection |
| 32, only if the selection isn't 0 | The SHA-256 of the selected PCRs' values when the data was sealed, in their order |
| 12 | A random nonce |
| the data's length | The data, encrypted with AES-256-GCM |
| 16 | The GCM tag |

Everything before the nonce is the associated data, so changing any of it fails the tag. The key is a persistent AES-256 key that the vault generates at installation and never exports. A blob whose tag fails is `BadBlob`. A blob sealed at a value below the counter's current one is `RolledBack`. A blob sealed to PCRs whose values have changed since is `PcrMismatch`, which is checked before anything is decrypted.

## Files

In the order of `cardlang.json`:

| File | Contents |
|---|---|
| `constants.card` | The error set, key numbers, labels, and the persistent state |
| `cbor.card` | Reading request maps and writing response maps |
| `identity.card` | The device key: getPublicKey, sign, attest, and the signature of an attested read |
| `csr.card` | makeCsr: the certificate signing request, its DER built by hand |
| `counters.card` | readCounter, incrementCounter and raiseCounter |
| `pcrs.card` | readPcr and extendPcr, and the digest of selected PCRs that sealing uses |
| `seal.card` | seal and unseal |
| `commands.card` | setBackendKey, lock and verifyCommand |
| `entry.card` | Installation, the phases and the command dispatch |

`basic.scenario` is a short session to run or debug: getInfo, a counter before the lock, provisioning, the lock, then a counter, a seal, a PCR and a seal to it.

## Checking, building and running

From the repository root, in the uv environment:

```bash
uv run clc check examples/device-vault
uv run clc build examples/device-vault
uv run clc run examples/device-vault/basic.scenario --backend pyvm
uv run python -I examples/device-vault/check.py . --backend interp
```

- `build` writes the image to `examples/device-vault/build/device-vault.clvm`. It's about 23 KB, with 6.3 KB of code, and the applet needs 685 bytes of stack, 42 bytes of persistent state and 128 bytes of session state.
- `run` accepts `--backend interp`, `pyvm` or `cvm`, the C VM, once it is built (`ports/host/README.md`).
- In VS Code, with the CardLang extension, open `basic.scenario` and use **CardLang: Run Scenario**, or **CardLang: Debug Scenario** to step through the applet.

## The independent check

`check.py` provisions a vault, locks it and uses it, 139 checks in all, and checks every response with code of its own, without reusing any of the applet's logic. It has its own CBOR codec, and uses `cryptography` to parse the certificate signing request, verify the vault's signatures, and sign commands as the backend would. It covers:
- the phases: every use command before the lock, every provisioning command after it, and a lock with no backend key;
- the CSR, whose signature, key and common name are checked as X.509;
- signatures and attestations, which verify against the public key, and the signature count;
- counters going up, refusing to go down, and stopping at the top, and attested reads of them;
- PCRs: extending, reading with and without an attestation, sealing to them, a change to a selected PCR and to one not selected, and a new session starting them at zero;
- sealing and unsealing, a change to any byte of a blob, a blob moved to another counter, and a blob retired by raising its counter;
- signed commands: a valid one, a replay, a lower sequence number, a changed payload or sequence number, another backend's key, a command for another device, and malformed signatures;
- malformed maps;
- a power cut during each change to persistent state, which leaves the state as it was.

`tests/run_checks.py` runs it on every backend, together with the scenario.
