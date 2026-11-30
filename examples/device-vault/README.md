# Device vault

A service for the firmware of a microcontroller with TrustZone-M, written in CardLang against the Base Profile and its raw binding. The FIDO2 and PIV examples are smart-card applets, answering a reader. On a microcontroller, the caller is the device's own firmware, running in the normal world, and what it needs is somewhere to keep what it mustn't be able to leak or rewind: a key it can use but never read, secrets bound to this one device, counters that only go up, and a way to tell a genuine command from the backend from a forged one.

The vault keeps all of that on the secure side. A compromised application in the normal world can ask the vault to sign, but can't take the key away. It can't open another device's sealed data, roll a counter back, or replay a command it once saw.

## What it does

- **Identity.** At installation the vault generates a P-256 key, the device key. Its private half never leaves the vault. The firmware can get the public key and a PKCS#10 certificate signing request for it, ask for signatures over 32-byte digests (the signature a TLS client makes during its handshake), and attest to a server's nonce. An attestation signs a fixed label, the nonce and the signature count, so it can never pass for a TLS signature. Every signature is counted.
- **Sealed storage.** Up to 1024 bytes of data go in, and a blob only this vault can open comes out. The firmware keeps the blob wherever it likes. Each blob is tied to one of the counters: raising that counter retires every blob sealed before, which is how old secrets are retired after an update.
- **Monotonic counters.** Eight `u32` counters that only go up, for firmware version floors, configuration generations or metering. A power cut leaves a counter at its old value or its new one.
- **Signed commands.** The backend's public key is set at provisioning. A command signed with the backend's private key, for this device, with a sequence number above the last one accepted, passes. Anything else fails. The firmware acts on a command only after the vault has accepted it.

**Provisioning, then use.** A new vault is in its provisioning phase: the factory makes the CSR, sets the backend's key, and then locks the vault. The lock is for good. After it, the provisioning commands answer `Locked`, and before it, the commands for normal use answer `NotProvisioned`. There's no PIN, since the caller is the firmware itself.

**Left out:** an unlock or a factory reset (which would itself need a signed command), trusted time, and telling one normal-world caller from another.

## Messages

A request is a command byte, then a CBOR map with small integer keys, as CTAP does. A request with no parameters may leave the map out. A successful response is a CBOR map, and a failure is one of the applet's errors, which the raw binding reports with its code.

| Code | Command | Request | Response |
|---|---|---|---|
| `01` | getInfo | — | 1: version, 2: locked, 3: signature count, 4: number of counters |
| `02` | getPublicKey | — | 1: the 65-byte point |
| `03` | makeCsr | 1: common name (text, 1–64 bytes) | 1: the request, in DER |
| `04` | sign | 1: a 32-byte digest | 1: the signature, in DER |
| `05` | attest | 1: a nonce of 16–64 bytes | 1: the signature, in DER, 2: the signature count it signs |
| `10` | seal | 1: data (0–1024 bytes), 2: counter | 1: the blob |
| `11` | unseal | 1: a blob | 1: the data |
| `20` | readCounter | 1: counter | 1: its value |
| `21` | incrementCounter | 1: counter | 1: its new value |
| `22` | raiseCounter | 1: counter, 2: value | 1: the value |
| `30` | setBackendKey | 1: the backend's 65-byte point | — |
| `31` | lock | — | — |
| `32` | verifyCommand | 1: payload (0–1024 bytes), 2: sequence number, 3: the signature, in DER | 1: the payload's SHA-256 |

getInfo and getPublicKey work in both phases. makeCsr, setBackendKey and lock work only before the lock, and the rest only after it.

**The errors** are `Malformed` (1), `UnsupportedCommand`, `NotProvisioned`, `Locked`, `NoBackendKey`, `BadCounter`, `CounterExhausted`, `NotHigher`, `BadBlob`, `RolledBack`, `BadSignature`, `Replayed` and `ResponseTooSmall` (13), numbered in that order. Every map is validated before it's read: an unknown key, a repeated key, a wrong type, a wrong length or bytes after the map are all `Malformed`.

**What gets signed:**
- **an attestation:** `CardLang device-vault attest v1`, the nonce, then the signature count as four big-endian bytes;
- **a command:** `CardLang device-vault command v1`, the device's 65-byte public key, the sequence number as four big-endian bytes, then the payload. Including the public key ties a command to one device.

**A sealed blob** is 34 bytes longer than its data:

| Bytes | Contents |
|---|---|
| 1 | The format, `01` |
| 1 | The counter's number |
| 4 | The counter's value when the data was sealed, big-endian |
| 12 | A random nonce |
| the data's length | The data, encrypted with AES-256-GCM |
| 16 | The GCM tag |

The first six bytes are the associated data, so changing any of them fails the tag. The key is a persistent AES-256 key that the vault generates at installation and never exports. A blob whose tag fails is `BadBlob`. A blob sealed at a value below the counter's current one is `RolledBack`.

## Files

In the order of `cardlang.json`:

| File | Contents |
|---|---|
| `constants.card` | The error set, key numbers, labels, and the persistent state |
| `cbor.card` | Reading request maps and writing response maps |
| `identity.card` | The device key: getPublicKey, makeCsr (the request's DER built by hand), sign and attest |
| `counters.card` | readCounter, incrementCounter and raiseCounter |
| `seal.card` | seal and unseal |
| `commands.card` | setBackendKey, lock and verifyCommand |
| `entry.card` | Installation, the phases and the command dispatch |

`basic.scenario` is a short session to run or debug: getInfo, a counter before the lock, provisioning, the lock, then a counter and a seal.

## Checking, building and running

From the repository root, in the uv environment:

```bash
uv run clc check examples/device-vault
uv run clc build examples/device-vault
uv run clc run examples/device-vault/basic.scenario --backend pyvm
uv run python -I examples/device-vault/check.py . --backend interp
```

- `build` writes the image to `examples/device-vault/build/device-vault.clvm`. It's about 14 KB, with 4.6 KB of code, and the applet needs 545 bytes of stack and 42 bytes of persistent state.
- `run` accepts `--backend interp`, `pyvm` or `cvm`, the C VM, once it is built (`vm/c/README.md`).
- In VS Code, with the CardLang extension, open `basic.scenario` and use **CardLang: Run Scenario**, or **CardLang: Debug Scenario** to step through the applet.

## The independent check

`check.py` provisions a vault, locks it and uses it, 99 checks in all, and checks every response with code of its own, without reusing any of the applet's logic. It has its own CBOR codec, and uses `cryptography` to parse the certificate signing request, verify the vault's signatures, and sign commands as the backend would. It covers:
- the phases: every use command before the lock, every provisioning command after it, and a lock with no backend key;
- the CSR, whose signature, key and common name are checked as X.509;
- signatures and attestations, which verify against the public key, and the signature count;
- counters going up, refusing to go down, and stopping at the top;
- sealing and unsealing, a change to any byte of a blob, a blob moved to another counter, and a blob retired by raising its counter;
- signed commands: a valid one, a replay, a lower sequence number, a changed payload or sequence number, another backend's key, a command for another device, and malformed signatures;
- malformed maps;
- a power cut during each change to persistent state, which leaves the state as it was.

`tests/run_checks.py` runs it on every backend, together with the scenario.
