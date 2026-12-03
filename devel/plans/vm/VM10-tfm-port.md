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

## 5. Progress

**Step 1 drafted 2026-11-30:** `vm/journal.md`, JNL-1 to JNL-30, for the user's review. Choices made in it that the plan left open:
- **flash assumptions:** each program unit written once per erase, and a cut program may leave unstable bits, so after a cut tail the journal starts a fresh log sector rather than programming next to it;
- **base pages float:** each logical page lives in any sector of the base area, with a version number, and a spare sector takes each rewrite. A checkpoint never overwrites the only copy of a page;
- **an `Applied` sequence number per page** makes checkpoints restartable page by page, with no reliance on replaying the log being idempotent;
- **segments are written as updates happen,** through a small staging buffer, so a transaction needs no RAM copy of its data. Aborts write nothing; an update aborted inside a transaction writes a cancel record;
- **every update's end flushes the staging buffer,** inside a transaction too, so reads never consult it and two updates never share a segment. The first draft left the end of an update inside a transaction unstated, which the user's questions brought out. A table of terms now opens the document;
- **an update on its own is one self-committing record** in the common case: a PIN try is 32 bytes of log;
- **spares are a figure of the layout,** *k*, at least 1. A checkpoint takes the first spare after the base sector written last, so a busy page rotates through all of them. Recovery finds the sector written last from the copies' Applied numbers, so the rotation survives a restart with no new header field. Added at the user's request, for wear leveling;
- **no sizes are fixed by the design:** at the user's request, the document names no application and gives no defaults. §11 lists what each build chooses (flash geometry, partitions, *L*, *k*, staging size, index entries and a transaction's index allowance) and the formulas for what follows, including the atomic capacity every included image's largest atomic write must fit. The sizes for the first target are chosen in step 5;
- **walkthroughs:** at the user's request, the document follows one small region through an update on its own, a read, a transaction and its abort, a power cut during a commit, a checkpoint, a checkpoint cut short, and recovery, with a diagram at each step;
- **diagrams:** Mermaid sequence diagrams for an update, a transaction and a power cut with recovery; Mermaid state diagrams for the life of a base sector and a log sector; and the checkpoint as one grid of steps by sectors. All five Mermaid diagrams were rendered with Mermaid 10.9.1 to check them;
- **log wear:** a checkpoint erases only the log sectors its epoch wrote to, and nothing that already reads as erased, so early checkpoints cost no extra wear. The log is the wear hotspot, and *L* is what a build raises to extend it. A shared pool of sectors for the log and the base area was considered and left out, for a simpler allocator and recovery;
- **covered index entries are dropped:** at each commit, committed entries wholly inside one of the commit's segments leave the index, so a counter written many times holds one entry. The user found that a small index makes checkpoints come long before the log fills; this fixes the common case, and the sizing section now says how *N* and *L* relate. Folding every commit into the pages, which the user asked about, is the setting *N* = *A*, with its wear cost spelled out, not a separate design;
- **a consistency review** (at the user's request) found 18 problems, all fixed. The two that could lose data: a record written again after a failed read-back could, if the first copy later read right, break a valid commit's count, so retries now carry a flag and a failed commit record gives `CL_FATAL`; and a region whose log headers were all lost would have been formatted again, so recovery now formats only pages still as formatting left them. The others: the log's wear arithmetic and when it really is the hotspot, a layout identifier covering the whole geometry, missing sizing limits, any program unit, copies done in chunks, recovery's steps reordered with its log reset no longer opening a needless epoch, the key sweep moved to the HAL, *log sector number* named apart from a commit's sequence number, and eight smaller wording and reference fixes;
- **a second review,** by me and by an independent reviewer with a fresh context (at the user's request), found four critical problems, all fixed: recovery could erase live commits when it judged one sector spent (now the whole epoch must be); a program or erase the power cut could read right once and be trusted for good (now recovery never appends to the newest log sector, copies its last commit forward, rewrites a page left with two copies, and every sector is erased right before use, unless this run erased it); free space wasn't counted so as to keep the retry margin (now whole free sectors, and the transaction capacity *T* is a choice of the build, at most (*L* − 2) × *u*, since a *T* near the whole log forced a checkpoint at almost every transaction); and the covered-entry rule could drop the newer of two segments in one commit. Consequences: at least two spares; an epoch number in each log header, so a checkpoint no longer erases the old log and a log sector costs one erase per use; and one log sector opened at every start. Also fixed: retries' CRC and place, key slots in one transaction and the sweep after every rollback, the begin check and in-order writes for the atomic capacity, failed header read-backs, the walkthrough's starting state (now with two spares), wear with several busy pages, a buffer filled exactly, empty updates and commits, equal versions and mixed layouts, recovery's index, and the index entry size;
- **a third review,** by a fresh independent reviewer on power-cut safety only (at the user's request), found 4 critical problems, 2 major and 1 minor, all confirmed and fixed: the copy-forward missed a cut commit when recovery itself was cut (now the last valid commit of the whole log is copied, unless a record follows it in its sector); a checkpoint at a start could fold half a commit (now it folds every commit but the last, and copies that one); retries paired by position could pair the wrong records (now a retry record names exactly where the failed copy starts, the copy is byte for byte the same, and every attempt to open a sector uses up its number); a sector wasn't closed after a failed read-back (now it is); recovery's page rewrite could leave three copies (now a confirmation unit, programmed once a copy is checked, picks the page, and spares go back to at least one); and a failed copy wasn't erased (now it is). The reviewer's fix for the checkpoint at a start, one more reserved sector, could still run out under repeated cuts, so the fold-all-but-the-last checkpoint replaced it, and *T* keeps its bound. Epoch numbers went, because the old log must stay readable while the last commit waits to be folded: a log sector is now free when it holds no live record, and live records include the chain of copies a retry record names;
- **formatting is eager,** every page written once, so a page that later has no valid copy is detected, and the journal fails closed instead of resetting state;
- **the transaction capacity** is (*L* − 1) × (sector payload − largest record): one sector kept for a write that doesn't read back, and one record's length lost at each sector boundary. The first draft said *L* − 2 sectors, for "a sector lost to a cut program", which the user questioned. A cut ends its own transaction, and the space check before the next one accounts for it, so it needs no margin;
- **key maps are partitions,** so they commit with the data, and a sweep destroys backend keys the committed map doesn't name.

V-54 and V-55 record the TF-M and journal choices in `vm/decisions.md`.

**The working model, 2026-11-30 to 2026-12-01.** Before the C module, the design was built in Python (`src/cardlang/journal/`), over a simulated flash that can cut the power at any program or erase, and checked by `tests/journal_check.py`: random sequences replayed with a cut at every flash operation, cuts during recovery, failed read-backs, and failing closed. It found what three paper reviews had missed:
- the confirmation must be ⌈4⌉ bytes, not one program unit;
- one confirmation can fade after recovery has trusted it, so there are two (JNL-7);
- clean restarts copied the last commit every time, until the log was full: recovery now seals its copy, and a newer copy replaces an older one;
- the capacity bound forgot the sector a transaction starts in: *T* ≤ (*L* − 3) × *u*, at least 4 log sectors;
- a single failed read-back at a start could leave no log sector: a sector whose header failed is tried once more, and recovery releases the sector of its own failed copy.

It also showed that JNL-3's "anything in between" let a half-written record read invalid at one start and valid at a later one, which no recovery can survive and no flash does: bits only drift towards the erase value. JNL-3 now says so: the simpler of the two ways out, adopted when the user closed the review rounds.

`tests/journal_mutants.py` puts 16 known flaws back into the model one at a time: the widened bench catches 9. Of the 7 that get through, one is unreachable with the reserve of free sectors, and six need rare chains of events (many recovery cuts in a row, or a cut at one write that fades later). Directed tests for those were proposed and set aside for now, at the user's call. `journal_check.py` is a row of `run_checks`.

**Step 2 done 2026-12-01: the journal in C.** `vm/c/journal/cl_journal.{h,c}`, a rule-by-rule port of the model: C11, no heap, fixed tables a build may lower, warning-free on MSVC and clang. One design change: recovery reads the log in a single pass, keeping only the transaction it's gathering and each log sector's range of tags, instead of the whole log. It's linked into the test library, and `src/cardlang/journal/cjournal.py` drives it through cffi with the Python flash behind its callbacks, so `tests/journal_check.py --journal c` checks it exactly as it checks the model. On every layout and sequence tried, the two make the same flash operations, and the bench passes on both. The port found one more case in the model: releasing a copy's sector at a start is safe only while its original still reads valid, or a copy written after a failed read-back, the commit's only instance, could be erased; both versions now have that rule, and JNL-22 says so. Next: step 3, the host HAL on the journal.

**Step 3 done 2026-12-01: the journal-backed host HAL.** `cl_host_use_journal` puts the host HAL's partitions and keys in the C journal over a flash simulator in the HAL (32 sectors of 4 KiB, NOR programming that only clears bits). Each partition gets its own region: the application's data and a key map of 8 slots, so key changes commit with the data and roll back with it. Every session start recovers the journal from the flash, as after a restart, and the commit hook stops the flash right before the program that would commit, so `interrupt` is a real power cut. The test library gains `cvm_new_journal`, and the harness the `cvmj` backend. The scenario corpus, the FIDO2, PIV and device-vault checks and the example scenarios all pass on it, and `run_checks` runs them. Two departures from §3.2: the flash isn't kept in a file, since a recovery at every session start already exercises the restart, and a commit that writes nothing (an empty transaction) has no program for the hook to cut, so it isn't counted. Next: step 4, the TF-M skeleton on QEMU.

**Step 4 done 2026-12-01: the TF-M skeleton on QEMU.** `vm/tfm/`: the CARDLANG partition, an out-of-tree Application RoT with one stateless service that answers a ping; the non-secure image, tf-m-tests' `app_broker` with the bridge as its thread, which turns framed requests on the UART into PSA calls; `build.sh`; and on the host `src/cardlang/harness/tfm_bridge.py` and `tests/tfm_hello.py`, which boot the images on QEMU and make four calls. They pass locally under WSL (Ubuntu 24.04), and `.github/workflows/tfm.yml` does the same on GitHub's Ubuntu 24.04 runner (not yet run: the branch isn't pushed). Choices made:
- **isolation level 2,** with TF-M's IPC backend and an IPC-model partition, as §6 expected; the build and the calls work at that level;
- **TF-M 2.3.1** and tf-m-tests at the same tag;
- **Arm GNU Toolchain 14.3.rel1,** fetched and checked against its SHA-256: TF-M 2.3.1 refuses the `gcc-arm-none-eabi` 13.2 that Ubuntu 24.04 packages, for a compiler bug;
- **the bridge's frames** open with two magic bytes, so that the host skips the boot log on the same UART, and the bridge announces itself with a `ready` frame;
- **one link fix:** tf-m-tests' broker and TF-M's NS interface library call each other, so the non-secure CMake declares the cycle.
Still open for step 5: how AN521 hands the partition a flash region of its own (§6). Next: step 5, the HAL on TF-M.

**Step 5 done 2026-12-01: the HAL on TF-M.** `vm/tfm/hal/hal_tfm.{h,c}`, in the CARDLANG partition, with TF-M's crypto and ITS partitions now built. Choices made:
- **the flash:** at isolation level 2 an Application RoT can't reach the flash, since AN521 grants it only a fixed list of named peripherals. At the user's call, a second partition of ours, CARDLANG_FLASH, a PSA RoT, owns a region of 32 sectors after the platform's areas and serves read, program and erase within it to CARDLANG alone (V-56);
- **keys** as JNL-26 describes them: PSA persistent keys in a range of 16 backend slots per application, named by an 8-byte map entry in the journal, swept after each commit, rollback and recovery; volatile and command keys are PSA volatile keys. The map entry now carries a used flag, so that 0 is a valid key identifier, and JNL-26 says so;
- **key policies:** one PSA key per CardLang key, its policy covering every use of its type through PSA's enrollment algorithm (CBC and GCM for AES, ECDSA and ECDH for P-256);
- **no Mbed TLS calls of our own:** HKDF goes through PSA key derivation, and the scalar reduction of a generated P-256 key is a few lines of C, so the partition needs only the PSA client API;
- **inputs in chunks** of 512 bytes to the crypto service, whose buffers are 5 KiB: messages are hashed in parts and signed as hashes, and CBC and GCM run as multi-part operations. Results go through a 4 KiB buffer, so the HAL writes nothing on a failure (HAL-8);
- **the test hooks** in this build: the host HAL's generator, which then also makes the keys the HAL generates (imported into PSA), so that both HALs compute the same results.

The plan's "the C VM's own tests in the partition" became a differential check, since the C VM's tests are the harness corpus and the VM isn't in the partition yet: `vm/c/test/hal_check.c` makes one fixed sequence of calls to every HAL function (storage, transactions, a restart, power cuts at commits, every key and crypto operation, keys in transactions, cut and restarted) and reports a hash per section. `tests/tfm_hal_check.py` runs it in the partition and compares it with the host HAL's report, from the `hal_check` program the C VM's build now makes. The 14 sections agree, on the first run, with the host built by MSVC and by gcc. Writing the check found one bug in it: a record read an output length before the call that set it, since C leaves the order of a call's arguments open. The TF-M workflow runs the check. Next: step 6, the VM in the partition.

**Step 6 done 2026-12-02: the VM in the partition.** `vm/tfm/partition/` now runs the C VM, one context for each applet built into the firmware, and the device vault, FIDO2 and PIV run there side by side: each one's scenario passes on QEMU, with the raw binding and with ISO 7816. It's the C VM's first run on a 32-bit target, and it needed no change. Choices made:
- **the applet table** is made by CMake at configure time from the images `CARDLANG_TFM_IMAGES` names, as constant arrays the VM reads in place (IMG-12), each with its SHA-256, so the host can check that it drives the image it compiled;
- **the service** has a call for each of the VM's entries, with the applet's number first in the request, and answers with the binding's own response: the raw envelope (BP-53), or data and status word. A second output gives the VM's full result, for the harness, which checks trap kinds;
- **memory:** each applet has a VM context and a HAL context, and its SESSION, STACK and operation areas come from one 16 KiB arena. An operation context is 32 bytes here, since a PSA operation is a handle on TF-M;
- **installing** zeroes the applet's data partition through the journal and clears its key map (`cl_tfm_hal_clear`), then runs `on_install`.

Found on the way: a setting and a call number with the same name, which gave every entry a budget of 12 instructions; and TF-M's signing rules, which don't sign the non-secure image again when only it changes, so `build.sh` removes the signed images first. An image's debug section holds its source paths as the compiler was given them, so Windows and Linux builds of one program differ in those bytes: `tests/tfm_applets.py` compiles the images for the firmware and for the run the same way.

Open: **an applet that was installed before a restart.** The VM has no entry that marks an applet as installed without running `on_install`, so a real device needs one, with a flag for it in the journal. It doesn't show on QEMU, whose flash is new at every start; it must be solved before hardware. (Solved in VM11.) Next: step 7, the `tfm` harness backend.

**Step 7 done 2026-12-02: the `tfm` harness backend.** All of the harness's tests pass on the C VM in the partition, on QEMU, with the same counts as on the other backends: the 35 tests of the corpus, the device vault's check (99), FIDO2's (59), PIV's (69), and the three example scenarios. The VM, the HAL and the journal needed no change. It takes about three minutes. Choices made:
- **images are loaded at run time,** since each corpus test is a program of its own: the test build's service has a call that takes an image in parts into a 32 KiB buffer, and one that starts it as the only applet, on erased storage. They're for tests, not the installation of applets that T6 leaves for later: nothing authenticates the image;
- **one QEMU for each card,** so that no test sees another's state;
- **messages up to 3072 bytes,** from 1280: the vault's and PIV's checks use responses of 2048;
- **`tests/tfm_suite.py`** runs all of it for the workflow, and requires `ALL PASS` as well as an exit status of 0, because the scenario runner exits with 0 even when a test fails.

Not covered: a session start here doesn't restart the device, as it does on `cvmj`, so recovery on the target is checked only by an interrupted commit and by the HAL check. Next: step 8, the figures and the documentation.

**Step 8 done 2026-12-02: a build without the test calls, the figures and the documentation.** The figures are in `vm/tfm/README.md`: 31 KB of code for the VM, the HAL, the journal and the two partitions' services, 61 KB of RAM for the CARDLANG partition, and at most 4,680 bytes of stack over the whole suite. Figures of the test build would have been wrong, so `CARDLANG_TFM_TEST` now selects it, and it's off by default. `tests/tfm_production.py` checks the other build from blank flash, and the workflow makes and checks both. Found on the way:
- **the HAL check, which erases the storage, was a call of every build.** It's now only in the test build, with the other test calls;
- **the production paths of random numbers and key generation** had never been compiled. They work on QEMU;
- **zeroed flash opens:** a region with no valid header is new to the journal (JNL-22), so the erase of unusable storage that step 6 added for QEMU wasn't needed, and is gone. What fails closed is a journal for other partitions, and the new check presents one.

**Afterwards, at the user's request, the firmware's images lost their debug information,** which was 61% of them: 27 of 45 KB. `clc build --no-debug` leaves the section out, and the firmware's build refuses an image that has it. Images without it are also byte-identical when built on Windows and on Linux.

**VM10's steps are all done.** What a device needed next, outside this plan: resuming an installed applet after a restart, which needs an entry in the VM and a flag in the journal, since installing again erases the applet's data and keys (done in VM11); TF-M's own provisioning, seed and signing keys; and a choice of hardware (T3).

## 6. Risks and open questions

- **Power-loss correctness** is the whole point of the journal and the easiest thing to get subtly wrong. The exhaustive cut-point testing of step 2 is its answer, so the journal doesn't move to the target before that passes.
- **PSA differences.** TF-M 2.3 comes with Mbed TLS 4.1 and TF-PSA-Crypto, while the host HAL uses Mbed TLS 3.6. Some calls, such as the bignum the host HAL uses to reduce generated EC scalars, may have to become plain PSA key generation.
- **TF-M's build** is heavy: CMake, a cross toolchain, MCUboot and manifests. CI on Linux carries it, and the plan doesn't ask for a Windows build.
- **The flash region** must be secure (through the SAU and the MPC) and the partition's alone. How TF-M's AN521 platform hands a flash area to a partition other than ITS needs a look in step 4.
- **Isolation level.** TF-M's level 1 doesn't isolate partitions from each other, and levels 2 and 3 do. The VM runs untrusted applet bytecode, though the VM itself confines it (V-1), so level 2 is the likely choice. Step 4 decides.
- **Hardware** comes after QEMU (T3). The choice then is between boards with TF-M support, such as Nordic's nRF5340 DK, ST's B-U585I-IOT02A or NXP's LPC55S69-EVK.
