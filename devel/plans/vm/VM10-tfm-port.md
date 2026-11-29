# VM10 — The C VM as a TF-M secure partition: detailed sub-plan

Planned 2026-11-29, at the user's request. This is the first port of the C VM to a microcontroller target. It goes where the project aims, a software secure enclave on TrustZone-M: the VM runs as a secure partition of Trusted Firmware-M (TF-M), next to TF-M's crypto service, and the firmware of the normal world talks to applets through it. Two analyses came first, in conversation with the user. The OS base: TF-M, rather than an RTOS such as Zephyr or Tock alone. The storage: a transaction journal of our own, rather than TF-M's ITS or an embedded filesystem. No filesystem with a permissive licence offers atomic commits across several writes, and the one that does, Reliance Edge, is GPLv2.

## 1. Decisions

| # | Question | Decision |
|---|---|---|
| T1 | The OS base | **TF-M,** on Armv8-M with TrustZone. The VM is a secure partition (an Application Root of Trust) |
| T2 | Persistent storage | **A transaction journal of our own,** on a flash region that only the partition can reach. It's built and power-cut tested on the host first, as a storage module the HALs share |
| T3 | The first target | **QEMU's MPS2 AN521 only,** TF-M's reference platform. It runs in CI, and hardware is chosen later |
| T4 | The normal world | **TF-M's bare non-secure test application.** A bridge in it forwards messages; transports come later |
| T5 | Applets | **One partition holds many applets,** each a VM context with its own storage area and key namespace (HAL-5). Adding an applet doesn't change TF-M's manifest |
| T6 | Scope of the first version | **The raw binding, with applet images built into the firmware.** The ISO 7816 transports (USB CCID, NFC) and installing applets at runtime come later |
| T7 | The first applet on the target | **The device vault** (WP14, `devel/plans/spec/WP14-device-vault.md`): a service for the normal world, with identity and signing, sealed storage, monotonic counters and signed commands, over the raw binding. FIDO2 and PIV are smart-card applets, and they run on the target as conformance checks |

## 2. Where it starts

- **The C VM** (`vm/c/`): a C11 library with no heap, no threads and no I/O. The platform's main loop calls `cl_vm_install`, `cl_vm_session_start`, `cl_vm_command` and so on (V-6). Its RAM bookkeeping is 252 bytes on 32-bit, its stack about 1 KB, its code 16 KB for Cortex-M4 (VM7, VM7b).
- **The HAL contract** (`vm/hal.md`, `vm/c/include/cl_hal.h`):
  - all cryptography goes through the HAL (HAL-1), and keys never reach application memory (HAL-21);
  - persistent storage is a byte partition per application, with atomic updates, transactions, read-your-writes and recovery (HAL-15 to HAL-20, HAL-6);
  - constant time (HAL-29);
  - HAL-24 already describes how to keep key creation transactional over a backend like PSA, which creates keys immediately.
- **The host HAL** (`vm/c/hal-host/`, 527 lines): it runs on the PSA Crypto API, through Mbed TLS 3.6. Its storage lives in memory.
- **TF-M 2.3** (LTS to 2029) brings PSA Crypto through TF-PSA-Crypto and Mbed TLS 4.1. It also brings secure partitions with manifests and PSA IPC between the worlds, ITS and PS storage, and the AN521 platform under QEMU.

## 3. The design

### 3.1 The journal (`vm/c/journal/`)

A portable C module over an abstract flash device: read, program and erase, with its geometry (sector size, program unit, erase value). The platform gives it a region. The HAL sees a set of partitions, one per applet, each with HAL-15 to HAL-20's semantics.

- **The layout:** a base image of every partition, in sectors of its own, and a log area of rotating sectors.
- **An update** appends a record to the log: the partition, an offset, a length, the new bytes, and a CRC. Inside a transaction, records are written as updates are made, and they belong to the transaction until it commits.
- **A commit** appends one commit record: a sequence number, the transaction's records, and a CRC. Writing it is the atomic point. An atomic update outside a transaction is a transaction of one record.
- **Reads** return the base image overlaid with committed records and the open transaction's own records (read-your-writes, HAL-16). An index in RAM gives the overlay. HAL-16 asks that a read's time not depend on the bytes it reads, and the overlay depends only on offsets.
- **A checkpoint** applies committed records to the base image a sector at a time, through a spare sector, so a power cut during it leaves either the old sector or the new. Then it frees log sectors.
- **Recovery** (HAL-6) scans the log, replays records up to the last valid commit, drops anything after it, and finishes an interrupted checkpoint.
- **Wear:** the log rotates through its sectors, and checkpoints are rare when changes are small, so a PIN counter costs a few bytes of log per try.
- **Keys:** the persistent-key map of HAL-24, from an applet's key identifiers to PSA key identifiers, lives in the same journal, so it commits and aborts with the applet's data.

**Testing the journal is most of the work.** The tests use a simulated flash device on the host, which can cut the power at every program and erase operation. For every cut point, in every test sequence, the recovered state must be either the state before the transaction or the state after it. The sequences are random updates, transactions, aborts and checkpoints, checked against a model in memory. The same flash simulator can also tear writes, programming only part of a unit.

### 3.2 A journal-backed host HAL

The host HAL gets a storage backend option: memory, as today, or the journal over a simulated flash device, kept in a file. With it, the existing scenario corpus and the FIDO2 and PIV checks run on the C VM over the journal. The harness's `interrupt_next_commit` hook becomes a real power cut in the simulator.

### 3.3 The partition (`vm/tfm/`)

- **The service:** a secure partition, CARDLANG, an Application RoT, with one PSA RoT service. Its calls are install, session start, session end, command and security reset, each naming an applet by number. The raw binding's envelope (BP-53) comes back to the caller. Requests and responses travel as PSA IPC input and output vectors, up to the profile's 1280 bytes (BP-48).
- **Applets:** a table of the applets built into the firmware, made at build time from their `.clvm` images. The images are trusted because the firmware is, through secure boot (V-1's authentication at install is the boot's job here). Each applet gets a `cl_vm`, a `cl_hal` bound to its own journal partition and key range (HAL-5), and its session memory. Its stack is shared, because only one applet runs at a time.
- **The HAL on TF-M:**
  - **crypto** goes through TF-M's crypto service, with the PSA API;
  - **persistent keys** are PSA persistent keys in an identifier range for each applet, with the HAL-24 map in the journal. TF-M's crypto service keeps their material, which never enters our partition. This is the only use of ITS, and it's indirect, through the crypto service;
  - **volatile keys** are PSA volatile keys;
  - **random** comes from `psa_generate_random`;
  - **storage** is the journal over a flash region given to the partition, through TF-M's flash driver.
- **The normal world:** TF-M's bare non-secure test application, plus a small bridge. It reads framed messages from a UART and forwards each to the partition as a PSA call, then writes back the answer.

### 3.4 Testing on the target

A new harness backend, `tfm`, drives an applet on QEMU over the bridge's UART. It offers the card interface of `src/cardlang/harness/README.md`, so the scenario corpus, the FIDO2 and PIV checks, and the virtual card can all run against the secure partition, as they do against `pyvm` and `cvm` (V-12). The QEMU build's flash is memory, so it doesn't survive a restart of QEMU. Persistence across power loss is tested on the host (§3.1), where power can be cut at every step.

### 3.5 Builds and CI

The partition and its HAL build with TF-M's CMake, as an out-of-tree partition, which TF-M supports with `TFM_EXTRA_MANIFEST_LIST_FILES` and `TFM_EXTRA_PARTITION_PATHS`. The VM library and the journal are the same sources as on the host. A Linux workflow builds TF-M with the Arm embedded toolchain and runs the `tfm` backend's checks under QEMU. Building locally on Windows isn't a goal of this plan.

## 4. The work

1. **The journal's design,** written down in `vm/journal.md`: the layout, the record formats, commit, checkpoint, recovery and wear, with HAL-15 to HAL-20 mapped to it. The user reviews it before the code.
2. **The journal and its power-cut tests,** on the host: the flash simulator, the model, and every cut point in every sequence. A row of `run_checks`.
3. **The journal-backed host HAL,** and the corpus and example checks run over it, with `interrupt` as a real power cut.
4. **A TF-M skeleton on QEMU:** an empty CARDLANG partition, the bare test app with its bridge, and the CI workflow that builds them and runs a hello-world call.
5. **The HAL on TF-M:** crypto, keys with their map, random, and the journal on the partition's flash. Checked with the C VM's own tests in the partition.
6. **The VM in the partition:** the built-in applet table, the service, and the raw binding.
7. **The `tfm` harness backend,** with the device vault's check on QEMU first, then the corpus and the FIDO2 and PIV checks, in CI.
8. **Figures and documentation:** code, RAM and stack of the partition, for VM8's footprint report, plus `vm/tfm/README.md` and the VM README.

Each step ends with its checks passing, and is committed on its own when the user asks.

## 5. Risks and open questions

- **Power-loss correctness** is the whole point of the journal and the easiest thing to get subtly wrong. The exhaustive cut-point testing of step 2 is its answer, so the journal doesn't move to the target before that passes.
- **PSA differences.** TF-M 2.3 comes with Mbed TLS 4.1 and TF-PSA-Crypto, while the host HAL uses Mbed TLS 3.6. Some calls, such as the bignum the host HAL uses to reduce generated EC scalars, may have to become plain PSA key generation.
- **TF-M's build** is heavy: CMake, a cross toolchain, MCUboot and manifests. CI on Linux carries it, and the plan doesn't ask for a Windows build.
- **The flash region** must be secure (through the SAU and the MPC) and the partition's alone. How TF-M's AN521 platform hands a flash area to a partition other than ITS needs a look in step 4.
- **Isolation level.** TF-M's level 1 doesn't isolate partitions from each other, and levels 2 and 3 do. The VM runs untrusted applet bytecode, though the VM itself confines it (V-1), so level 2 is the likely choice. Step 4 decides.
- **Hardware** comes after QEMU (T3). The choice then is between boards with TF-M support, such as Nordic's nRF5340 DK, ST's B-U585I-IOT02A or NXP's LPC55S69-EVK.
