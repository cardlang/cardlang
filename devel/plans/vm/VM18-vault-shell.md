# VM18: a shell on the device vault: plan

Planned 2026-12-28, on the branch `vault-shell`. The reader opens a serial terminal and gets a shell that runs in the normal world of a TrustZone-M microcontroller. Its commands call the device vault, TF-M and a view of the storage journal, and some of them attack all three. The shell has the same rights as any firmware in the normal world, so a command that is refused shows what the secure side protects.

It runs on two targets: QEMU, for readers without a board, and the nRF54L15 on Makerdiary's Connect Kit.

## 1. What there is now

- **The vault runs in TF-M** on both targets, behind one PSA service (`ports/tfm/include/cardlang_tfm.h`).
- **On the nRF54L15** the normal world is already a Zephyr application, built with the nRF Connect SDK (NCS). It holds the test bridge, `ports/tfm/ncs/src/main.c`. The kit's debug chip connects its UART to USB as a serial port.
- **On QEMU** the normal world is TF-M's test application, without Zephyr. Zephyr has a board for the same machine, `mps2/an521/cpu0/ns`, which builds TF-M with the application.
- **Zephyr has a shell** with history, completion and help, and a `devmem` command that reads any address.

**Tried on 2026-12-28:** Zephyr's shell sample for the QEMU board, built from the NCS workspace. It doesn't build there. NCS's own TF-M settings assume a Nordic chip, and with NCS's module left out, its copy of TF-PSA-Crypto doesn't fit TF-M's own crypto service. So QEMU needs a workspace of plain Zephyr, and there it works (step 1).

**Found while reading the code:**

1. **The normal world can restart the vault's session.** The service has calls to start and end a session and to reset every applet. A new session sets the PCRs to zero, so an attacker in the normal world can replay the measurements of a good boot. The vault's README says that a platform must prevent this. Our port doesn't, and a shell would show it to everyone (S1).
2. **The existing simulated power cut is too clean.** It's in test builds only, and it stops before any byte of the commit reaches the flash. A real cut can leave a record half written.
3. **On the nRF54L15 a torn record doesn't survive the restart.** Recovery on overwrite memory writes a stop record over what the cut left (JNL-33). On QEMU's flash the torn record stays until its sector is reused. The view has to explain both.
4. **A forbidden read ends differently on the two targets.** On QEMU, TF-M panics and the device restarts. NCS passes the fault to Zephyr, which prints it first. QEMU's half was seen in step 1. NCS's is from the code and hasn't been tried.

## 2. The commands

**`vault`**

| Command | What it does |
|---|---|
| `info`, `pubkey` | The vault's state, and its public key as PEM |
| `csr <name>` | The certificate request, as PEM |
| `backend_key`, `lock` | Provisioning. The lock is permanent, so it asks first |
| `sign <text>`, `attest <nonce>` | A signature, with the `openssl` commands that check it on the PC |
| `seal <name> <text> [counter] [pcrs]`, `unseal <name>` | The shell keeps the blob in normal RAM under its name, and prints it. `unseal` also takes a blob as hex |
| `counter read`, `inc`, `raise` | The counters |
| `counter run <n>` | Increments one until a key is pressed, for pulling the cable |
| `pcr read`, `extend` | The boot measurements |

**`backend`** plays the server. It signs commands for the vault, with `backend send <text>`, using a published demo key, which `vault backend_key` sets. In a real product that key is never on the device, and the command's help says so.

**`tfm`** shows what the vault stands on: TF-M's version, random bytes, and a key in TF-M's own crypto service that can sign but can't be exported.

**`journal`** (section 3): `show`, `watch` and `cut`.

**`attack`**

| Command | Expected |
|---|---|
| `read <address>` | The hardware blocks the read, and the device restarts. The data and keys are still there |
| `read ordinary` | The same read on normal RAM works, for comparison |
| `pointer` | Gives the vault an address in secure memory as its input. TF-M must refuse it |
| `flip <name> <byte>` | A changed blob is `BadBlob` |
| `rollback <name>` | Raises the counter, then opens the old blob: `RolledBack` |
| `replay` | Sends the last backend command again: `Replayed` |
| `export_key` | Asks TF-M for the vault's keys by their numbers, and to sign with them. It must be refused |
| `session` | Tries every call that could restart the vault's session (S1). The PCRs stay |

At the start, the shell says what it is: a demo, with TF-M's development settings and no secure boot. On QEMU it adds that the keys are not secret, because TF-M's random generator has a fixed seed there. It ends with three commands to try first.

## 3. The journal's view

`journal show` draws the region, then the current log sector:

```text
base   [0: page 0 v7]  [1: spare]
log    [2: #14 used]  [3: #15 current, 212 of 4096 bytes]  [4-9: free]

#15    segment  tag 41  vault data  4 bytes at 12   commits itself
       segment  tag 42  vault keys  8 bytes at 8
       segment  tag 42  vault data  1 byte at 1
       commit   tag 42  2 segments
```

That is a sketch. The numbers and the order come from the real thing.

- **`journal watch on`** prints the records that each command adds, right after the command. When a checkpoint runs, it prints which pages were rewritten and which sectors came free.
- **`journal cut`** arms a power cut at the next commit. The partition writes only half of the commit's record, then restarts the chip, and the journal recovers as it would after a real one. The shell reminds the user that this is a simulated cut and that pulling the cable is a real one.

**The best case for the cut is `vault backend_key`.** It replaces a key and changes a variable in one transaction. After a cut, `journal show` lists its segments with no commit, and `vault lock` answers `NoBackendKey`: neither change happened. A counter is one segment that commits itself, so on the nRF54L15 only a stop record is left where it was cut.

**On the secure side,** a build option `CARDLANG_TFM_DEMO` adds two calls, off by default and refused together with `CARDLANG_TFM_TEST`:

- *journal*: the geometry, the pages, the log sectors, and the records of one log sector. For a record it gives the type, tag, partition, offset, length and whether it's valid. **It never gives the data**, and the reply is built field by field so that no buffer goes out whole. It reads the flash through the journal's own functions and changes nothing;
- *cut*: arms the cut.

Sizes and offsets show which variable a command changed, which is the point here and is why a product must not have the option. The keys come from the chip's own generator, unlike in a test build.

## 4. The work

1. **The shell on QEMU, with TF-M alone.** Make a workspace of plain Zephyr, at a version whose TF-M is 2.3.1, and run Zephyr's shell sample on it. Then read secure memory with `devmem` and see what happens. *Done when* the shell answers on QEMU, survives a forbidden read by restarting, and the workspace is a manifest in the repository. If it can't be made to work, stop and look at S2 again.

   **Done on 2026-12-29.** Zephyr v4.5.1 carries TF-M 2.3.1, and `ports/tfm/shell/west.yml` is the manifest: 9 repositories, about 1 GB. The Nordic workspace's Zephyr SDK, 1.0.1, is the one this Zephyr asks for too. Zephyr's `shell_module` sample builds for `mps2/an521/cpu0/ns` without changes, in 43 seconds from scratch, with `CONFIG_DEVMEM_SHELL=y`. On QEMU 8.2.2:

   - the prompt comes half a second after QEMU starts;
   - `devmem 0x28100000`, normal RAM, reads a value;
   - `devmem 0x38000000` (secure RAM) and `devmem 0x10080400` (the secure image) print TF-M's `FATAL ERROR: SecureFault`. The device then restarts by itself, and the prompt is back within a third of a second. No setting was needed for that;
   - after the restart, TF-M finds its storage as it was: it doesn't create its flash layout again.
2. **The CARDLANG partition in that build.** NCS's `CMakeLists.txt` already passes our partition to TF-M. The part that isn't Nordic's moves to a file that both builds include. *Done when* `vault info` answers on QEMU.

   **Done on 2026-12-29.** `ports/tfm/partition/zephyr.cmake` is the shared part. The NCS firmware built with it is byte for byte the one built without it, for a build without the test calls. The test build was only built. Neither has run on the kit. The shell is in `ports/tfm/shell/`, with its README. `vault info` answers on QEMU, before and after each of two forbidden reads and their restarts. That the vault's keys and data survive a restart isn't shown yet, since `info` reads the same on a new vault: step 4 has the commands for it.
3. **The vault's session belongs to the secure side (S1).** *Done when* the normal world can't bring the PCRs back to zero without restarting the device, and the port's checks pass in both kinds of build.

   **Done on 2026-12-29** (V-63). The build names the vault in `CARDLANG_TFM_BOOT_SESSIONS`. `tests/tfm_boot_session.py` extends a PCR, then tries every call that could reset it, alone and in a row: the PCR stays, and only a restart of the device brings it back to zero. It passes on a build without the test calls and on a test build in overwrite mode, and CI runs it. The port's other checks pass as before, on QEMU. A power cut injected into the vault's installation at the start leaves the vault unavailable and the device running. The NCS build compiles with the option, and hasn't run on the kit. Found on the way: Zephyr configures TF-M once per build folder, so it ignored a changed setting. `partition/zephyr.cmake` now makes TF-M configure again.
4. **`vault`, `backend`, `tfm` and `attack`,** in `ports/tfm/shell/`, in C, following `vm/c-style.md`. The client part, which builds the requests and reads the answers, is separate from the shell's commands, so that firmware can use it as an example. *Done when* every command in section 2 gives its expected answer on QEMU.

   **Done on 2026-12-29.** A script typed every command of section 2 but `journal` into the shell on QEMU: 78 checks, all as expected. The printed `openssl` commands were run as they are, and accept the signatures, the attestations and the CSR. After the forbidden reads, the vault has the same key, the lock and its counters, and opens a blob from before when it's pasted as hex. A signature takes about 0.15 seconds on QEMU. None of it has run on the kit.

   Differences from section 2 as it was planned: the names have underscores, because the formatter puts spaces around a hyphen; the last sequence number is in TF-M's internal trusted storage, so that the demo backend goes on after a restart; and `attack session` is new, since a reader can't type a PSA call. Ten other addresses were read, each on a fresh QEMU, and every one gave a value or a restart. On the kit, where Zephyr gets the fault first, step 6 has to check that the shell comes back.
5. **`journal`,** with the demo option. *Done when* the view agrees with an independent reader: a script that parses QEMU's flash by the README's formats. A cut at each commit of `vault backend_key` leaves the old state, on both kinds of memory.

   **Done on 2026-12-30**, on QEMU only. The view agrees with the independent reader, `tests/journal_reader.py`, on both kinds of memory, also after checkpoints and restarts: 66 checks on each. A cut of `backend_key`, `lock`, a counter, a signature or a backend's command leaves the old state. A build without the option refuses the two calls, and the option can't be on together with the test calls.

   **The attack** found calls with which the normal world could restart the device. 172 calls of the fuzzer restarted it 120 times. Three things are fixed in `cardlang_partition.c`:
   - *A call without a request.* The partition asked TF-M for the request all the same. Now it asks only for one that is there.
   - *The list of applets in a buffer that is too small* made the partition write past it, which TF-M answers with a panic. Now the call is refused.
   - *A request that is too long* was cut short and served. Now it's refused.

   On the final code, 63,000 calls caused no restart, on flash, on overwrite memory and on a build without the demo calls, and the vault worked afterwards. One call in 16 went to the flash service, and none got through. The port's checks on upstream TF-M pass on both kinds of memory, and so does its test suite.

   Differences from the plan: `cut` takes a number, to cut a later commit; `watch` prints the records before the command's own answer; and the caller names a record by its number in the sector, not by its place in the flash, so that it can't have the bytes in the middle of a record read as one.
6. **The kit.** The same shell in the NCS build, on UARTE30. Writing it **erases the whole chip, so the user is asked first**. *Done when* the test of step 7 passes on the kit, and the counter survives the cable being pulled while `vault counter run` is running.

   **Done on 2026-12-31.** `CARDLANG_TFM_SHELL=ON` makes `ports/tfm/ncs/build.sh` build the shell, whose TF-M settings are now in a file that the bridge's build shares, `ports/tfm/ncs/tfm.conf`. The secure side uses 67 of its 80 KiB. Step 7's test doesn't exist yet, so the scripts of steps 4 and 5 ran over the serial port instead:

   - every command, with the printed `openssl` commands: 78 checks, all as expected. The shell comes back after a forbidden read, in 0.6 seconds, and names the address;
   - the journal's view against `tests/journal_reader.py`, with the region read through the debug probe, and a cut of `backend_key`, `lock`, a counter, a signature and a counter's run: 28 checks, all as expected;
   - 47 resets at random moments of `vault counter run`: the counter had the last value shown or one more;
   - 5 pulls of the cable during `vault counter run`: the counter never had less than the last value received. It had 3 to 5 more, which are lines lost on the way: the script held back up to 4, and the kit's USB controller sends several at a time;
   - the port's checks and the test suite on the bridge's test build.

   **The fuzzer restarted the kit,** which it never did on QEMU. The cause is TF-M's port to the chip, which takes an address without memory for the normal world's. Our partition can't see the address, and the normal world may restart this firmware anyway, so `ports/tfm/README.md` documents it and the fuzzer leaves that address out here. Another 14,000 calls then caused no restart.

   **The kit's USB controller loses characters** that follow a pause of 1 to 3 ms, such as a call to the secure side makes: 43 of 60 answers to `vault info` were garbled. A busy wait of the same length does the same, and the controller's source has a receive timeout of 1 ms. On this board the shell now waits 3 ms after each call (`call_pause.c`). None of 340 answers was garbled after that. The test of step 7 has to send whole lines, since single characters sent faster than one every 2 ms get lost too.
7. **A test,** `tests/tfm_shell.py`: it types the commands and checks the answers, on QEMU or a serial port, and verifies the signatures with `cryptography`. CI runs it on QEMU, in a job of its own. It also checks that a build without the option refuses the two demo calls.

   **Done on 2026-12-31.** The CI job passed on its first run. The test has three parts, each on a new device: the commands, the journal and, on request, malformed calls. On QEMU they run side by side, 117 to 120 checks in 7 seconds, on flash and on overwrite memory. The build without the option passes too, with 83. On the kit, 97 checks pass in 110 seconds, most of it for writing the chip three times. `tests/journal_reader.py` reads QEMU's flash through QEMU's own protocol, and on the kit the comparison is left out. Two more things than planned: the commands printed for OpenSSL also run as they are, and `--fuzz` sends malformed calls.

   To see that the test can fail, it ran on two firmwares broken on purpose. It noticed step 5's restart bug, an attack that changes nothing, wrong offsets in the journal's view, and a power cut that comes too late.
8. **The browser trial (S6).** Build QEMU for WebAssembly, run the QEMU image from step 4 in a page on this PC, and measure three things: the time to the first prompt, the time of `vault sign`, and the size of the download. *Done when* the numbers are here and S6 is settled. At most two days, and nothing waits for it but the page.

   **Done on 2026-12-31, in a day.** The shell runs in a browser tab, with QEMU 11.2 built by its own recipe for WebAssembly, for this one board. On a laptop with a Core i7-1360P:

   | | Measured | Limit of S6 |
   |---|---|---|
   | First prompt, from a saved state | 0.2 to 1.0 s | 15 s |
   | First prompt, with a full start | 5 s in Edge, 14 to 15 s in the app's slow phases | 15 s |
   | `vault sign` | 1.1 to 1.3 s in Edge, 2.2 s on the efficient cores only, 3.6 s at worst | 3 s |
   | A restart, as after `attack read secure` | 4 s, 11 s at worst | |
   | `backend send`, the slowest command of the tour | 5.6 s | |
   | Download, compressed with gzip | 5.8 MB, 5.1 of them QEMU | |

   The worst values come from the browser inside the Claude app, which had fast and slow phases, about three times apart. The likely cause is that Windows moves a background window to slow cores, but no slow phase was caught together with the comparison loop, so this isn't proven. A slow phone or an old PC may be as slow.

   **What it took:**
   - *Waiting for input.* Emscripten's `ppoll` is a stub, and its `poll` aborts under Asyncify, so nothing typed arrived. A patch of about 70 lines gives QEMU a wait of its own.
   - *Speed.* The recipe makes every function suspendable. Leaving out the interpreter and the processor's helpers (`ASYNCIFY_REMOVE`) made a signature a third faster.
   - *The start.* The page loads a state of the machine that was saved at the prompt, 256 KB. Every reader then starts from the same device. The state belongs to one build of QEMU and of the image, so the build has to make it anew each time.
   - *The headers.* A service worker of ten lines adds COOP and COEP. It was tried in Edge, on a server that sends neither.

   Pointers, attacks, the backend and a power cut with the journal behave as on normal QEMU, and OpenSSL accepts a signature made in the browser. **Not tried:** Firefox, Safari, a phone, and the service worker next to the guide's playground. `tests/tfm_shell.py` can't drive the page yet. The trial's files are in `~/qemu-wasm/trial` in WSL, and nothing of them is in the repository.
9. **The reader's way in.** A page in the guide under *Try it*: a tour of about ten commands, first on QEMU, then on the board. A reader should be able to start with one downloaded file and one command, without building anything (S4).

   **Done on 2026-12-31, and published.** The page is `guide/docs/vault-shell.md`, "Attack a device vault". Its text is a tour of nine command blocks, each with a button that types them, and the terminal stays in view next to it. The browser goes on from a saved state, and the first prompt took 1.5 s in Chromium on this PC, from a local server.

   `ports/tfm/shell/browser/` builds what the page needs. Its script built QEMU from scratch in 6 minutes here. `tests/vault_shell_browser_check.py` goes through the tour in a browser, and then on to the playground, which isn't affected by the headers that QEMU needs. The guide's workflow builds all of it and runs the test in Chromium, Firefox and WebKit.

   One thing differs from S4. The ready image is on the site, next to the page, and not attached to a GitHub release, so it's always the one that the page runs.

   Publishing the page also publishes a build of QEMU, and the GPL asks for its source to be offered with it. The source is in the GitHub release `qemu-wasm-11.2.0-1`, and the licence texts are next to the page. The two scripts that run in the page with QEMU can also be used under the MIT licence, because Apache 2.0 isn't compatible with GPL version 2.

   In the first run on GitHub, the tour passed in all three browsers. WebKit didn't load the guide's search on this page, so the page now has its own copy of that script. GitHub's firmware also printed less than the one on this PC, whose build folder still had older settings from before step 6, with isolation level 1 and not 2. After a build from scratch, all of the shell's tests passed here again. When a build's settings files move, delete the build folder.

   On the published site, the device first didn't start for a reader who came through a link in the guide. The theme then keeps the document of the first page, and the page waited for a service worker of that one. The test had missed it, because the theme only does so for the addresses in the site map, and those were not the test server's. Now they are.

   Still open: nobody has tried the page on a phone, only in a window of a phone's size.

Steps 1 to 5 and 8 don't need the kit. The first version worth showing is after step 4.

**We attack it ourselves before anyone else does,** as part of step 5: every call of the service with bad lengths, bad pointers and calls out of order, typed from the shell or sent by a small fuzzer in the normal world.

**After step 9: a prose pass on the texts.** The page became *CardLang on TF-M*. It first explains the microcontroller, the two worlds, TF-M and the vault, with a drawing, and follows one device, an irrigation controller, through the tour. The page about the passkey became *CardLang in a desktop simulator*. It starts with a scenario and a breakpoint, and connects the browser after that. Both keep their addresses. In the shell, each refusal now says what its error means, and each attack says what the attacker does. The READMEs of the port, the shell, the board and the vault start by saying what they are about.

## 5. What it doesn't claim

- **There is no secure boot**, and the debug port is open. The demo is about attacks from the normal world, not about someone who can rewrite the chip.
- **On QEMU nothing is secret.** It shows the behaviour. The isolation there is QEMU's model of TrustZone.
- **Starting over:** a locked vault stays locked. On QEMU, starting it again gives a new device. On the board, the chip has to be erased and written again.
- **Another board** needs TF-M and Zephyr support, and a flash region and driver for our journal (`ports/tfm/README.md`). The shell itself doesn't depend on the board.

## 6. Risks

| Risk | What we do |
|---|---|
| Plain Zephyr and our partition don't build together on QEMU | Steps 1 and 2 come first, before any command is written |
| The secure side outgrows its 80 KiB on the nRF54L15, 71 of which are in use with three applets | The demo firmware holds only the vault. The journal view reuses the partition's response buffer |
| The kit's serial port drops pasted text, since its debug chip holds about 512 bytes | Blobs have names, so nobody has to paste one. Lines are limited to 256 characters |
| QEMU in the browser is too slow, or breaks with a new browser | The page also has the download, which doesn't depend on it |
| The view and the journal's formats drift apart | The view uses the journal's own decoders, and step 5's script checks it from the outside |

## 7. Decisions

| ID | Question | Options | Recommendation |
|---|---|---|---|
| S1 | The normal world can restart the vault's session and so clear the PCRs | (a) an applet can be marked, at build time, as having its session run by the secure side: the partition installs it and starts its session at boot, and refuses the normal world's session and reset calls for it; (b) leave it, and have the shell say so | (a). Measured boot is one of the vault's features and the article names it. An informed reader will try this within minutes |
| S2 | What the QEMU half is built with | (a) plain Zephyr, a second workspace; (b) TF-M's test application, which we already build, with a small shell of our own | (a). It's what a real product looks like, and the shell's code is the same on both targets. (b) is the way out if step 1 fails |
| S3 | What the nRF54L15 half is built with | (a) NCS, as now; (b) the plain Zephyr workspace, so that one covers both | (a). It works today and signs in 2 ms, not 190. (b) would spare readers Nordic's licence, and can be tried later |
| S4 | How readers get it | (a) a ready QEMU image attached to a GitHub release, started with one command, and build instructions for the board; (b) build instructions for both; (c) as (a), with a ready image for the board too | (a). Building TF-M is too much to ask of someone who is curious. (c) needs a look at Nordic's licence for binaries first |
| S5 | Where the page goes | (a) in the guide, under *Try it*; (b) in `ports/tfm/` only | (a), with the build instructions in `ports/tfm/shell/README.md` |
| S6 | Should the shell also run in the guide, in the reader's browser? | (a) yes, if the trial of step 8 shows a prompt within about 15 seconds and a signature within about 3, with the download of S4 kept beside it; (b) no, only the download | (a). A terminal is all it needs, and the reader installs nothing |

S1 to S5 were decided on 2026-12-29, all as recommended. S6 is (a): the trial of step 8 met its limits on 2026-12-31.

**What is known about S6.** QEMU has been buildable for WebAssembly since version 10.1, which calls it experimental. It has no WebAssembly code generator, so the guest runs in QEMU's slow interpreter. A patched QEMU outside the project (`ktock/qemu-wasm`) has one. The speed with our image is in step 8. For comparison, on normal QEMU our test build takes 112 million instructions to start. QEMU's threads need two HTTP headers (COOP and COEP) that GitHub Pages doesn't send. A small service worker in the page can add them, and it must not disturb the guide's playground. QEMU is under GPLv2, so publishing the build means publishing its source and our build script too.

Publishing the image and the page is asked for separately, when they're ready.
