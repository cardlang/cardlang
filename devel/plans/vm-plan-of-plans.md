# CardLang VM — Plan of plans

Status: V-1 to V-8 decided 2026-11-19 (V-5 to V-8 as recommended). **VM0 done 2026-11-19:** `vm/README.md`, `vm/decisions.md` (V-1 to V-12) and the shared harness `tools/harness/`. **VM1 drafted 2026-11-19:** `vm/execution-model.md` (VEX-1 to VEX-50), V-13 to V-18. **VM2 drafted 2026-11-19:** `vm/hal.md` (HAL-1 to HAL-31), the draft headers, V-19 to V-23. **VM3 drafted 2026-11-19:** `vm/bytecode.md` (BC-1 to BC-38) and `vm/image-format.md` (IMG-1 to IMG-13), version 0, V-24 to V-28. **VM4/VM5 stages 1 to 4 done 2026-11-20:** the prototype compiler and VM pass all 28 runtime tests and the FIDO2 check, and compile all 151 programs. **VM4/VM5 complete 2026-11-20:** stage 5 is the measurement report `plans_and_notes/VM5-measurements.md`. **VM4b drafted 2026-11-20:** compiler improvements and two tests; FIDO2's stack need is now 837 bytes (`VM5-measurements.md` §8). **VM6 drafted 2026-11-20:** bytecode version 1 (short forms), FIDO2's code is 7,021 bytes (`VM5-measurements.md` §9). Version 1 stays living through VM7. **WP12 (the PIV applet) complete 2026-11-21:** a second corpus. `VM5-measurements.md` §10 tells general findings from FIDO2-specific ones. Next: VM7, the C VM. Parent: CardLang Draft 0.2 (`spec-draft-0.2`).

## 1. Context

Draft 0.2 specifies the language and the Base Profile 1, but not how a program runs. Annex B §B.11 records only informative ideas: a small stack interpreter, bytecode in flash, bounded frames, no heap. This plan turns them into a VM design and an implementation.

The VM is **not part of the language specification**. Its documents go in a new top-level `vm/` folder, as the profile went in `platform/`. Where the VM must honour a language rule (traps, atomicity, frame erasure), it cites the rule ID.

## 2. Decided goals (2026-11-19)

| ID | Decision |
|---|---|
| V-1 | **The VM trusts the bytecode.** The compiler and an off-device verifier establish every static guarantee. On the device, the image is authenticated once, at install (by the HAL); the VM then checks only the image header against its configuration. There is no on-device verifier and no per-instruction type or stack check. |
| V-2 | **RAM is the constraint, not code size.** The VM's own bookkeeping (its state, registers and internal tables) is fixed, independent of the application, and bounded. **Target: at most 1 KiB, aiming for a few hundred bytes.** Application storage (persistent and session globals, frames, operand stack, the request and response buffers) is sized by configuration and the compiler's report, and does not count toward that figure. |
| V-3 | **The product VM is portable C11** over a rich, well-defined HAL. Crypto, keys, randomness, persistent storage with transactions, and communication live in the HAL. Prototypes may be in Python. |
| V-4 | **A stack machine.** Rationale: compact code, a simple compiler, and the static call graph (FUN-5, RTF-7) makes the maximum stack depth a build-time number, so the stack needs no runtime growth or checks. |

## 3. Facts from the language that the VM relies on

These come from Draft 0.2 and keep the VM small. VM1 confirms the list.

- **No recursion, a static call graph (FUN-5).** Every frame size and the maximum stack need are computed at build time (RTF-7). One stack buffer, sized from the image header, is checked once at load (RTF-8).
- **No heap, no allocation, no pointers as values.** References and views exist only for the duration of a call (FUN-16), so they live in frames.
- **Few value kinds.** Integers up to 32 bits, `bool`, enums (no payload, no numeric value), and fixed-size aggregates (structures, arrays). Nominal types disappear at compile time. No floats, no 64-bit integers (TYP-8).
- **One command at a time** (TXN-14), at most one active transaction (TXN-10).
- **Deterministic traps** (RTF-4, RTF-5), all ending the command; the VM does not need to unwind into application code.
- **Platform obligations the VM inherits:** frame erasure on exit, traps included (PLT-35); `wipe` stores never removed (PLT-34); constant-time `equal` (PLT-31); atomic persistent assignment (STA-11).

## 4. Architecture sketch

```text
   host / transport (platform main loop)
          │  requests, session events
   ┌──────▼─────────────────────────────┐
   │ binding adapter (ISO 7816 / raw)   │  status words, raw envelope (BP-50..53)
   ├────────────────────────────────────┤
   │ VM core: loader, interpreter loop, │  traps, outcomes, frames, views
   │ memory regions                     │
   ├────────────────────────────────────┤
   │ native table (catalog APIs)        │  card.* calls by catalog index
   ├────────────────────────────────────┤
   │ HAL                                │  storage + transactions, crypto, keys, RNG
   └────────────────────────────────────┘
```

Design principles, to be confirmed in VM1:

- **A non-recursive interpreter loop.** A CardLang call does not recurse on the C stack, so the C stack depth is a small constant. A trap is a return code out of the loop, not a `longjmp`.
- **A VM context object.** The VM keeps no C globals; all bookkeeping is in one struct whose size is a compile-time constant, which is how V-2 is measured.
- **Aggregates stay in memory.** The operand stack holds 32-bit cells (integers, Booleans, enum ordinals, addresses). Structures and arrays are never pushed; they are copied between memory regions by block instructions.
- **Region-tagged addresses.** An address names a region (constants, persistent, session, frame, request, response) and an offset. A view is an address plus a length. Persistent accesses go through the HAL.

## 5. Work packages

Each package gets its own sub-plan in `plans_and_notes/vm-plans/VMn-*.md`, reviewed before drafting, as for the specification.

| WP | Output | Depends on |
|---|---|---|
| **VM0 Foundations** | This plan; a VM decision register (V-n) in `vm/decisions.md`; the `vm/` folder layout; the acceptance criterion: the existing runtime conformance tests and `check_fido2` pass on every VM | — |
| **VM1 Execution and memory model** | `vm/execution-model.md`: value representation; regions and addressing; views and references; frame layout (parameters, locals, temporaries, return information); calls and payload returns; the outcome register (`Ok`, `Err`, error code); traps and their effects (RTF-1, RTF-2, PLT-35); the execution budget (RTF-6); the VM context struct and its RAM bound | VM0 |
| **VM2 HAL interface** | `vm/hal.md` and a draft `cl_hal.h`: persistent storage (read, atomic write, begin, commit, abort, recovery), keys, crypto, randomness, session events; ownership of memory; error mapping to `CardError` (profile §4); what must be constant-time | VM0; can run alongside VM1 |
| **VM3 Bytecode and image format, version 0** | `vm/bytecode.md` and `vm/image-format.md`: the instruction set and its encoding; the image (header, function table, constant data, global layout, native import table, stack and frame figures) | VM1, VM2 |
| **VM4 Prototype compiler** | A Python compiler from the checked program (reusing the checkers' front end) to version-0 images, with a resource report (RTF-7, TYP-23) | VM3 |
| **VM5 Prototype VM** | A Python VM over a Python HAL (reusing the test crypto, CBOR and TLV), driven by the existing scenario files. Passes all runtime tests and `check_fido2`. Measures bytecode size, opcode frequencies, stack depth, and the bookkeeping state it actually needs | VM4 |
| **VM6 Bytecode revision** | A measured revision of VM3: encoding density, specialised and combined instructions, from the VM5 figures, mainly on the FIDO2 applet | VM5 |
| **VM7 C11 VM and a host HAL** | `vm/c/`: the product VM in portable C11, a host (PC) HAL implementation, and a harness that runs the same scenarios and `check_fido2` against it | VM6 |
| **VM8 Footprint report** | Measured RAM bookkeeping (V-2), stack and code figures for the FIDO2 applet; optionally a first embedded port | VM7 |
| **VM7b The second bytecode revision** (added 2026-11-21; no version change, user) | The PIV candidates of `VM5-measurements.md` §10.4 (compare-and-branch, `SLICEF` from a constant start, `ADDR` with a 16-bit offset, a typeless byte load), measured on both applets with the C VM, which shows each one's decoder cost as well as its code saving. Plus the shared error exits, which are compiler-only | VM7 |
| **VM7c Portable builds and CI** (added 2026-11-24, user) | The C VM built with plain CMake by any C11 toolchain; one `cvm` backend; a `checks` workflow running all of `run_checks` on Linux gcc, Linux clang and Windows MSVC (`vm/VM7c-portable-builds.md`) | VM7b |
| **VM9 Real-world bridge** (added 2026-11-21) | A host build of the C VM behind a virtual smartcard reader, such as vsmartcard's virtual PC/SC reader, so that real host software drives the applets: a browser and FIDO2 test sites for FIDO2, OpenSC and `pkcs11-tool` for PIV, GnuPG for OpenPGP | VM7 |
| **VM10 The C VM as a TF-M secure partition** (added 2026-11-29, user) | The first port to a microcontroller target: the C VM as a secure partition of Trusted Firmware-M on TrustZone-M, hosting several applets, with persistent storage in a transaction journal of our own, built and power-cut tested on the host first. First target QEMU's MPS2 AN521, with the raw binding and built-in applet images; a `tfm` harness backend runs the corpus and the example checks on it (`devel/plans/vm/VM10-tfm-port.md`) | VM7c |
| **VM11 Restarts and security resets** (added 2026-12-02, user) | An applet stays installed over a restart of the device, and a security reset clears every applet, as RTF-9 asks: an install record in the journal, a VM entry that resumes an applet, and a `restart` step in the harness. Needed before hardware. Detailed plan: `devel/plans/vm/VM11-restarts-and-resets.md` | VM10 |
| **VM12 C code quality** (added 2026-12-04, user) | All C code follows `vm/c-style.md`, and tools check it, with no change in what it does: layout and names proven by identical machine code, then each module's structure, starting with a small pilot. Detailed plan: `devel/plans/vm/VM12-c-quality.md` | VM11 |
| **VM13 A real board: the FRDM-MCXN947** (added 2026-12-06, user) | The CARDLANG partition on NXP's MCX N947: the TF-M checks that run on QEMU pass on the board, the journal works with its 8 KB sectors and 128-byte program units, and the crypto service uses the chip's EdgeLock Secure Enclave. QEMU stays CI's platform. Plan: `devel/plans/vm/VM13-mcx-n947.md` | VM10, VM11 |
| **VM14 The journal on memory without erase** (added 2026-12-06, user) | The journal runs on flash and on memory overwritten in place, RRAM and MRAM: no erase, whole-line writes, its own power-cut model, both modes checked with a power cut at every operation and in the TF-M checks on QEMU. Plan: `devel/plans/vm/VM14-overwrite-memory.md` | VM13 step 2 |
| **VM15 A real board: the nRF54L15-DK** (added 2026-12-06, user) | Takes VM13's place, whose board was out of stock. The CARDLANG partition on Nordic's nRF54L15: the six TF-M checks on the board, the journal on its RRAM in overwrite mode, upstream TF-M first and Nordic's TF-M (NCS) with the CRACEN accelerator second. QEMU stays CI's platform. Plan: `devel/plans/vm/VM15-nrf54l15.md` | VM14 |
| **VM16 The ports out of `vm/`** (added 2026-12-23, user) | `vm/` holds only the VM: the storage journal, the PC port and the TF-M port move to `ports/`, with the same machine code before and after. Plan: `devel/plans/vm/VM16-ports-folder.md` | VM15 step 5 |
| **VM17 Less RAM for the secure side** (added 2026-12-23, user) | The partition's RAM is what its applets need, and the nRF54L15's split gives the rest to the normal world. Plan: `devel/plans/vm/VM17-partition-ram.md` | VM16 |
| **VM18 A shell on the device vault** (added 2026-12-28, user) | A Zephyr shell in the normal world, on QEMU and the nRF54L15, whose commands use the vault and TF-M, attack them, and show the storage journal at work, also through a power cut. For the article, and for readers to try. Plan: `devel/plans/vm/VM18-vault-shell.md` | VM17 |
| **WP13 OpenPGP card applet** (added 2026-11-21) | A third applet: the OpenPGP card functional specification 3.4, P-256 subset, tested from day one with GnuPG through the bridge. It is done after VM7, because PIV already covers its shape (TLV data objects, PINs, P-256), and because its main payoff is the end-to-end test with GnuPG. What it adds: application lifecycle (TERMINATE DF, ACTIVATE FILE), private-key import, a persistent signature counter, PIN modes, and likely pressure for a second curve family (Ed25519, Curve25519) | VM7, VM9 |
| **WP15 AES-GCM in the Base Profile** (added 2026-11-29, user) | Authenticated encryption: `card.crypto.encrypt_aead` and `decrypt_aead` with `AeadAlgorithm.AesGcm` for `Aes128` and `Aes256` keys, one-shot, a caller's 12-byte nonce and an appended 16-byte tag, and a new `CardError.AuthenticationFailed`; natives 37 and 38; all three backends, with published test vectors (`devel/plans/spec/WP15-aes-gcm.md`). WP14's sealing uses it | VM7 |
| **WP17 FIDO2 resident keys and credProtect** (added 2026-12-11, user) | After FIDO's conformance tools: packed self-attestation, discoverable credentials in a fixed number of slots, getAssertion without an allowList and getNextAssertion, and the credProtect extension, so the FIDO2 example passes the tools' CTAP 2.0 module. Plan: `devel/plans/spec/WP17-fido2-resident-keys.md` | WP8, WP8b |
| **WP18 FIDO2 hmac-secret** (added 2026-12-14, user) | The hmac-secret extension (CTAP 2.1 §12.5) for the FIDO2 example: CredRandom derived per credential, makeCredential's and getAssertion's extension, getNextAssertion, both PIN protocols, the conformance tools' HMAC-Secret tests. Plan: `devel/plans/spec/WP18-fido2-hmac-secret.md` | WP17 |
| **WP14 The device vault** (added 2026-11-29, user) | A service applet for the normal world of a TrustZone-M device: a device identity key with a CSR, signing and attestation, sealed storage bound to monotonic counters, and signed commands from a backend, over the raw binding with CBOR messages, in two phases, provisioning then use (`devel/plans/spec/WP14-device-vault.md`). VM10's first applet on the target | VM7, WP15 |

**Order:** VM0, then VM1 and VM2 together, then VM3 to VM8 in sequence. VM4 and VM5 are one feedback loop and may be planned together.

## 6. Decisions for VM0

All four were decided 2026-11-19, as recommended (option (a)).

| ID | Question | Options | Recommendation |
|---|---|---|---|
| V-5 | Where the pure-software catalog APIs live (CBOR, BER-TLV, DER: 13 of the 34) | (a) a portable C native library shipped with the VM, not in the HAL; (b) in the HAL | (a). They need no hardware, and keeping them out of the HAL keeps every port's HAL smaller |
| V-6 | Who owns the transport | (a) the VM is a library: the platform's main loop receives a request and calls the VM (`install`, `session_start`, `select`, `command`, `session_end`); binding adapters ship with the VM; the HAL has no transport; (b) the HAL provides receive and send, and the VM owns the main loop | (a). It fits any transport (APDU, USB HID, a TrustZone-M call gate), and keeps the VM free of I/O |
| V-7 | How persistent storage is accessed | (a) only through HAL calls (read, atomic write, transaction), so any storage and any journaling scheme works; (b) memory-mapped reads plus HAL writes | (a), with (b) left as a later optimisation for targets with execute-in-place flash |
| V-8 | Applications per VM | (a) one application per VM context; a platform that hosts several creates several contexts, and isolation between them is the platform's; (b) a multi-application VM with isolation built in | (a) for now. It keeps the bookkeeping per context fixed and small |
