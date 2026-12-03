# VM11 — Restarts and security resets: detailed sub-plan

Planned 2026-12-02, at the user's request, after VM10. An applet must survive a restart of the device, and a security reset must clear every applet, as the specification asks. Both must work before the VM runs on hardware. The user agreed R3 and R5 on 2026-12-02, and the other decisions in §3 by starting the work on 2026-12-03. They are V-57 to V-60 in `vm/decisions.md`. Steps 1 to 6 are done (§8).

## 1. What is wrong today

**An applet doesn't survive a restart.** Whether an applet is installed is recorded only in `cl_vm`, in RAM. `cl_vm_load` always starts from "not installed", and the one way out of that state is `cl_vm_install`, which runs `on_install`. VEX-43 says that the context is set up again by `cl_vm_load` after a power loss, but not how it learns that the applet was installed. On TF-M, the service's install call also erases the applet's data and keys first, so after any restart the normal world can wipe an applet by installing it again.

Reproduced on QEMU on 2026-12-02: the device vault, built in, was installed and had its key. After a reset of the machine, a session start was refused. The flash region itself survived the reset: a journal for another layout, left there by the test build, still stopped the built-in applets from starting. No test covered it, because no backend ever loads an image again on storage it already used.

**A security reset isn't one.** RTF-9 and PLT-19 ask that it clear the volatile state of every application, and that the platform issue one after a fatal failure. In the partition:

- the RESET call ends the session of the one applet it names;
- `CL_FATAL` ends the command with no result, and nothing else follows. The HAL opens the journal again at the next call;
- so with several applets, the others stay in their sessions, with their session data, while the recovery drops their volatile keys;
- the buffers of the last request and response are never wiped.

## 2. What is there to build on

- **The journal** recovers from a cut at any point (JNL-22), and one update is atomic, so a small record in it is enough.
- **The compiler** gives every persistent global its offset, and knows its whole type. The image's header has only their total size, and no room to spare in its 72 bytes (IMG-3).
- **`psa_panic()`** makes TF-M restart the chip, every partition included: `CONFIG_TFM_HALT_ON_CORE_PANIC` is off in our build. It was read in the source, not tried from our partition.
- **QEMU's `system_reset`,** through its QMP socket, restarts the firmware and keeps the flash, which is memory. The bridge sends its `ready` frame again. Files given to QEMU's `loader` device are written again at each reset, so a test that restarts can't start from the blank flash file of `tests/tfm_production.py`. Without the file the region reads as zero, which is new to the journal too.

## 3. Decisions

| # | Question | Decision |
|---|---|---|
| R1 | Where the platform records an installation | **In the applet's own second journal partition, after its key map:** a state byte and the identity of what is installed, a SHA-256 over the applet's name and its storage fingerprint (R3). The record is written last, in one update, once `on_install` has succeeded |
| R2 | How the VM learns it | **A new entry, `cl_vm_resume(vm)`,** called after `cl_vm_load`: not installed becomes installed with no session, and nothing runs. The platform keeps the record, since the VM has no storage of its own (V-6) |
| R3 | A firmware update that changed the applet | **Agreed (user): the applet resumes if its stored data has the same shape.** The compiler puts a *storage fingerprint* in the image, over the persistent globals: their names, types and offsets. With the same fingerprint, a new version takes over the data, so a bug can be fixed on a device in use. With another, the applet doesn't start and its data stays, since the new program would misread it. Converting the data is separate work |
| R4 | Installing an installed applet | **Refused,** with no effect. Today it erases the applet. Nothing then removes an applet's data on a device. A factory reset is a separate decision |
| R5 | A fatal failure | **Agreed (user): the partition calls `psa_panic()`, and the chip restarts.** It's the strongest cleanup there is, since it restarts the crypto service too, and the journal is made to recover from it. The normal world restarts with it, and its call never returns |
| R6 | The RESET call | **It ends every applet's session in place,** without a restart: VEX-45 already defines it as a session end for every context. The normal world then isn't restarted by a call that only asks for clean applets |

**R3 was first the hash of the whole image.** That would have stopped an applet after any change at all, a one-line fix included, and even after a build from another folder, since the debug section holds source paths. The fingerprint can't tell when a new version keeps a global and gives it another meaning, or uses a key identifier for another purpose. That's for the applet's author.

**The alternative to R5,** which the user decided against, was to do in place what a restart does: drop every volatile key, open the journal again, load every applet and resume it. The normal world would keep running and get an error back. But after a fatal failure the partition's own memory may be what is wrong, and this would trust it. The cost of a restart is that a fault which comes back each time makes the device restart each time. A fault at the start itself doesn't loop, because then no applet starts and nothing panics.

## 4. The design

### 4.1 Install and start

**The storage fingerprint** is a SHA-256, in 32 bytes that the image's header gains (IMG-3). It covers a canonical description of the persistent globals in order of their offsets: each one's name, offset and type, with a type written out in full, down to the names and order of a struct's fields and of an enum's members. Paths, code, constants and session globals aren't in it. Renaming a persistent global changes it, which is stricter than the data needs, but it's what tells two globals of the same type that changed places.

**The install record** of each applet is 40 bytes, after its key map: the state (1 byte: 0 not installed, 1 installed), 7 reserved bytes and the applet's identity, the SHA-256 of its name in the applet table and its storage fingerprint. The name is there because a firmware update can change the order of the applets, and two applets can store data of the same shape. New storage reads as zero, which is "not installed".

**Installing,** for an applet whose state is 0:
1. Clear the applet's data and its key map, and sweep its keys, as today. An earlier install that was cut short may have left some.
2. Run `on_install`.
3. If it succeeded, write the record in one update. If not, clear again (BP-55).

A power cut before step 3 commits leaves the applet not installed, and the next install starts over. A cut after it leaves the applet installed, even if the caller never got the answer, so an install that finds the applet installed must be distinguishable from one that failed.

**At start,** after `cl_vm_load`: state 1 with this applet's identity resumes it. State 1 with another identity leaves it unavailable, and it can't be installed either (R3, R4). State 0 leaves it not installed.

The list of applets (`CARDLANG_TFM_APPLETS`) gets the state, so that the normal world knows whether to install.

### 4.2 Resets

- **After an entry that ends with no result,** the partition calls `psa_panic()` instead of answering. The same goes for a fatal storage failure in the partition's own calls, such as clearing an applet.
- **RESET** ends every applet's session and takes no applet number.
- **After each call,** the request and response buffers are wiped.

### 4.3 The harness

A new scenario step, `restart`: the device loses its RAM and starts again on the same persistent storage and keys. The applet must still be installed, with no session.

| Backend | What `restart` does |
|---|---|
| `interp` | Drops all session state and volatile resources |
| `pyvm` | Makes a new VM context on the same HAL storage, and resumes it |
| `cvm`, `cvmj` | Loads the image again into a new `cl_vm`, on the same HAL, and resumes it; `cvmj` also recovers the journal |
| `tfm` | Resets QEMU, and waits for the bridge's `ready` frame |

**On `tfm`, an interrupted commit becomes a real restart too,** since it's a fatal failure: the host gets a `ready` frame in place of an answer, and reports no result. Two things follow from a restart in a test build, whose images are in RAM:
- the image must be loaded again, without erasing the storage, so START needs a form that keeps it;
- the deterministic generator starts again from its default seed, so it would repeat bytes and keys it gave before the restart. The host seeds it again, with a seed that differs for each restart. Steps that depend on the exact bytes after an interrupt would differ from the other backends; none is known, and step 5 will show it.

## 5. The work

1. **The VM, the image and the specification:** `cl_vm_resume` in the C VM and its counterpart in the Python VM; the storage fingerprint in the compiler, the image header and the tools that read it; IMG-3 and VEX-43 to VEX-45 updated; R1 to R6, as agreed, in `vm/decisions.md`. A check that the fingerprint is the same after a change of code, constants, session globals or folder, and different after adding, removing, reordering, renaming or retyping a persistent global, a struct's field or an enum's member.
2. **The `restart` step** on the four host backends, and corpus tests: persistent state and keys survive a restart, session state and volatile keys don't, `on_install` doesn't run again, and an interrupted transaction is undone.
3. **The install record in the partition,** with the install order of §4.1, the refusal of R4 and the state in the applet list.
4. **Security resets in the partition:** `psa_panic()` on a fatal failure, RESET for every applet, and the buffers wiped. The first thing to try, since the rest depends on it, is that a panic in our partition does restart QEMU and that the journal and the persistent keys are there afterwards.
5. **`restart` on `tfm`,** and the whole suite again.
6. **Tests of their own on QEMU:**
   - the vault keeps its key and its counters over a restart, on the test build and on the build without the test calls;
   - a power cut at each commit of an install, then a restart: the applet is either not installed, and installs, or installed and complete;
   - two applets in sessions: a fatal failure in one, and a RESET, leave neither in a session;
   - an installed applet refuses to install again, and keeps its data;
   - a new version of an applet with the same stored data resumes with its data and keys, after a restart into a firmware that holds it. One whose stored data has another shape but the same size doesn't start, and the first version still does afterwards.
7. **Documentation:** `vm/tfm/README.md`, the harness README, and VM10's open points closed.

Steps 1 and 2 touch no TF-M code and can be checked by `run_checks` alone. Each step ends with its checks passing, and is committed when the user asks.

## 6. Not in this plan

- **A firmware update that changes the applets' storage.** The journal's layout covers every applet's partition size, so adding or removing an applet, or growing one's persistent state, makes the whole region unusable to the new firmware: no applet starts, whatever the fingerprints say. That's safe, since nothing is erased, but it rules out such updates until the layout can change. Updates that keep every applet's storage, such as fixes, work. R1's record changes the layout too, which costs nothing now, since no device holds data.
- **Moving an applet's data to a new version of it** (R3), and **a factory reset** (R4).
- **TF-M's provisioning, its seed and the signing keys,** and the choice of a board.

## 7. Risks

- **The persistent keys are in TF-M's own storage** (ITS), not in our journal. They should survive a restart like any ITS entry, and the sweep at start destroys only those that no key map names, but no test has restarted with one yet. Step 4 tries it first.
- **A restart of QEMU isn't a power cut on flash.** Its flash is memory, so a program is never half done. The host's power-cut tests of the journal remain the evidence for that.
- **A caller that gets no answer.** With R5, normal-world software must cope with a restart in the middle of a call, and work out what happened when it's back.

## 8. Progress

**Step 1, 2026-12-03: done.**
- **The fingerprint** is the last 32 bytes of the image's header, which is now 104 bytes (IMG-3, IMG-14). `clc disasm` shows it. The names of enum and struct types aren't in it, since renaming a type changes nothing that is stored. Adding a member at the end of an enum does change it, as planned, although the old data would still be read correctly.
- **`cl_vm_resume`** in the C VM, and `resume` in the Python VM, whose import of a saved state uses it too.
- **The host backends `pyvm`, `cvm` and `cvmj` already have a `restart()`,** because without it nothing would have tested the entry. On the C VM it fills the context and its RAM areas with garbage before loading again. Step 2 adds the scenario step, `interp`, and the corpus tests.
- **`tests/restart_check.py`** checks both, as three rows of `run_checks`.
- **The partition** now takes the header's size from `cl_vm.h`. It doesn't resume anything yet.

**Step 2, 2026-12-03: done.**
- **The scenario step `restart`** works on `interp`, `pyvm`, `cvm` and `cvmj`. The conformance README, the guide's table of steps and the editor's scenario grammar have it.
- **Two corpus tests.** `run-036-restart` checks what stays and what goes: persistent state and keys stay, session state, volatile keys and session operations go, and `on_install` doesn't run again. `run-037-restart-after-interrupt` cuts the power at a transaction, at a write and at a key's deletion, then restarts.
- **On `tfm` the runner skips both,** and prints SKIP for them, until step 5 gives that backend the step (`backends.NO_RESTART`).
- **The seeded generator goes on over a restart** on these backends, so it doesn't repeat what it gave before. `tfm` will need a new seed for that (§4.3).
- **`tests/restart_check.py`** keeps what a scenario can't show: the fingerprint, and the calls that must be refused.

**Step 3, 2026-12-03: done.**
- **The install record** is 40 bytes after each applet's key map. Clearing an applet zeroes the record and the key map first, in one update, and the data after, so a clear that is cut short leaves the applet not installed.
- **At a start** the partition compares the record with the applet's own identity, and resumes it or leaves it unavailable. An unreadable record makes it unavailable too.
- **Installing an installed applet** returns `PSA_ERROR_ALREADY_EXISTS`, so a caller that never got the first answer can tell.
- **The applet list** has a state for each applet: not installed, installed, other data, not loaded.
- **Two things from step 5 came early,** since nothing could be tested without them: `Bridge.restart()` resets QEMU through its QMP connection, and the test build's START call can keep the storage.
- **`tests/tfm_restart.py`** runs on both builds. It already covers most of step 6: the vault's key over two restarts, the refused second install, and new versions with the same and with other stored data. Step 6 still has the power cuts during an install and the sessions of two applets.
- **Until step 4,** an install whose record can't be written is cleared, and reports no result or a storage failure.

**Steps 4, 5 and 6, 2026-12-03: done together,** since a fatal failure that restarts the chip broke the corpus's interrupt tests on `tfm` until the host could load its image again.
- **A panic does restart QEMU,** and the journal and the persistent keys are there afterwards. The build script sets `CONFIG_TFM_HALT_ON_CORE_PANIC=OFF`, because TF-M's Debug build type, and one of its boards, halt instead.
- **Where it panics:** an entry with no result, a fatal failure in an install or a clear, and a storage failure that the VM had no result for. Not during the start (§3).
- **RESET** takes no applet number, and ends every applet's session.
- **Wiped after each call to an applet:** the request, the response, and the HAL's memory for inputs and results, which the plan didn't name.
- **`restart` on `tfm`** loads the image again and keeps the storage. The test generator gets a new seed at each restart. No corpus test depended on the bytes after one.
- **`tests/tfm_restart.py`** now has step 6's tests as well: a power cut at each of the vault's 4 install commits, and a fatal failure and a security reset with three applets in sessions. An interruption comes just before the commit is written. A cut after it, before the caller gets the answer, isn't tested.

**Step 7, the documentation,** was written with each step.
