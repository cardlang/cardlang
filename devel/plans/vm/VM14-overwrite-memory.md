# VM14: the journal on memory without erase (RRAM, MRAM)

**Status: done on 2026-12-06.** Planned the same day. Asked for by the user after the nRF54L15 study (`devel/notes/nrf54l-rram.md`): the journal gets two modes, one for flash and one for memory that is overwritten in place, done properly rather than by emulating erase.

## 1. The goal

The journal (`vm/journal.md`, `vm/c/journal/`) runs on two kinds of memory:

- **Erase memory,** as today: flash, erased a sector at a time, each program unit programmed once between erases.
- **Overwrite memory:** RRAM and MRAM. No erase. Written a *line* at a time (16 bytes on the nRF54L15), any value over any value, each write rewriting its whole line.

In overwrite mode the journal never erases and never writes a line it doesn't need to, so a line is written about once per use of its sector: about 10,000 uses on the nRF54L15, against about 1,250 with TF-M's driver and an emulated erase, or 5,000 with an emulated erase done well.

Done means: both modes specified in `vm/journal.md`, both in the model and the C journal, both passing the power-cut check with a power cut at every operation, and both selectable in the TF-M HAL, with overwrite mode exercised in CI on QEMU.

**MRAM** is treated as overwrite memory. The journal only needs what the two share: no erase, writes in whole lines, any value over any value. They differ in endurance (MRAM's is usually far higher), in line size, and in what a cut write leaves; the mode takes the line size as a parameter, and the power-cut model below assumes the worst of either. The mode is named for the behaviour, not the technology.

## 2. What changes, in outline

**The geometry (JNL-1)** gets a *kind*: erase or overwrite. For overwrite memory the program unit is the line, there's no erase value and no erase operation, and the "sector" is just the journal's unit of allocation: a size the build picks, a whole number of lines. The kind goes into the layout identifier (JNL-4).

**Telling new from old without erase.** Today an erased unit ends the log (JNL-9), and erase is what makes a sector's old contents disappear. In overwrite mode old records stay in place until overwritten, so:
- **Every record's CRC is seeded with its log sector's header CRC,** which includes the log sector number, unique for the region's life (JNL-8). A record left from an earlier use of the sector fails its CRC under the new header, and ends the log there. Recommendation: do this in **both** modes, so there's one format; in erase mode it costs nothing.
- **Retiring instead of erasing.** Where the journal now erases a sector so that it stops counting (an old copy of a page after a checkpoint, JNL-19 step 2.5; the other copies at recovery, JNL-22 step 3; every sector at formatting, JNL-6), overwrite mode *retires* it: one write over its header's lines with a pattern that can't be a valid header. Opening a log sector (JNL-10) just writes the new header over the old one.
- **Writing a spare** no longer needs it erased first. A stale header in it is overwritten by the new one, which is written last as now; until then the new data under the stale header fails its data CRC.
- **Confirmations** (JNL-7) must not be matched by stale ones left by an earlier occupant: they're the header's CRC, and the version in the header changes every rewrite, so they can't match; step 1 confirms this, or seeds them too.

**What a power cut does (JNL-3) for overwrite memory.** The flash model rests on physics: bits only move towards the erase value, so what reads wrong never later reads right. RRAM and MRAM give no such promise. The overwrite model assumes the worst:
- a cut write leaves each line it covers old, new, or anything else, and the line may read differently at every later start, in any direction;
- writes that finished before the cut are complete and stay complete;
- lines the cut write didn't cover are untouched. This is why the unit must be the whole line.

The flash design relies on "invalid stays invalid" in places, such as a commit that recovery found invalid and that must never count later. Overwrite memory gives a tool flash lacks: recovery can overwrite what it found invalid, so it stays invalid. Step 1 finds every such place and settles each, most likely with recovery retiring the torn tail of the log, and any page copy it rejected, before it writes anything else.

**Wear (JNL-27)** is restated per line: in overwrite mode a line is written once per use of its sector, plus one write of the header lines to retire it. Lines past the end of a sector's log aren't written at all in that use.

## 3. Questions

The user took every recommendation on 2026-12-06.

| | Question | Recommendation |
|---|---|---|
| Q1 | Seed record CRCs in both modes, or only in overwrite mode | **Both:** one format, one code path, no cost in erase mode. Pre-release, so no compatibility to keep |
| Q2 | Whether overwrite mode may still erase when a platform offers it | **No:** retiring is enough, and a mode that never erases is simpler to prove |
| Q3 | How overwrite mode is checked in CI, with no RRAM board in CI | **On QEMU's AN521:** the flash service gets an overwrite mode over its emulated flash (writes go through without erase, 16-byte lines). The TF-M checks then run in both modes. The nRF54L15 itself is checked by hand, when there's a board |
| Q4 | Where the branch starts: `main`, or `mcx-n947`, which holds the HAL's larger program units (VM13 step 2), still unpushed | **Merge VM13 step 2 to main first** through its own PR, since it's board-independent and VM14 builds on it; then branch from main |
| Q5 | Whether an uncorrectable line that faults on read is the journal's problem | **No, the flash service's:** the journal's interface returns bytes. If the nRF54L15 faults on a torn line, its flash service reads in a way that reports the line as bad (all ones, say), which the journal treats like any other torn line. Settled on the board |

## 4. How it's proven

- **The specification first:** the new and changed rules in `vm/journal.md`, with every place the flash design relies on "invalid stays invalid" listed and resolved for overwrite mode.
- **The model and the C journal,** as now, against each other with `--trace` hashes, over a simulated memory of each kind. The overwrite simulator enforces whole-line writes and no erase, and its cuts leave lines old, new, random, or changing between starts.
- **`journal_check.py`** gets overwrite layouts (16-byte lines, sectors of a few hundred bytes for speed, and the nRF54L15's real sizes for space), with a power cut at every operation, plus failed read-backs, cuts during recovery, and many clean starts in a row, as JNL-30 lists.
- **Erase mode unchanged in behaviour:** the existing layouts still pass, with the hash changing only by the CRC seeding (Q1).
- **TF-M:** the six TF-M checks on QEMU in both modes.
- **The board,** when there is one: the power-cut tests from the study note, run by a supply switch on a GPIO.

## 5. The steps

1. **The design in the specification.** `vm/journal.md`: the kind in JNL-1 and JNL-4; JNL-2 and JNL-3 split by kind; CRC seeding in JNL-9; retiring in JNL-6, JNL-10, JNL-19, JNL-22; wear in JNL-27; sizing in JNL-28 and JNL-29; the tests in JNL-30. Every reliance on "invalid stays invalid" found, and settled. Reviewed by the user before any code.
2. **The model.** The Python journal and its simulated memory in both modes, with the overwrite cut model; `journal_check.py`'s overwrite layouts passing on the model alone.
3. **The C journal.** The same in `vm/c/journal/`, and the host HAL's flash simulator; the power-cut check passing on C with the same hashes as the model, in both modes. The journal's RAM and code size measured: the mode should add little to either.
4. **The TF-M HAL and flash service.** `cardlang_flash.c` reports the kind, and on QEMU can run as overwrite memory (Q3). `tfm_store.c` passes the kind and line size to the journal. The six TF-M checks pass in both modes, on both firmwares.
5. **The end.** Figures and documentation: `vm/tfm/README.md`, the guide's platform reference where it describes flash, and the study note brought up to date. The nRF54L15's flash service (whole-line writes through the write buffer, `POF` set to Wait, reads that survive a torn line) waits for the board, in VM13 or its successor.

Each step ends with its checks passing, and is committed through a branch and a pull request when the user asks.

## 6. Risks

- **A gap in the power-cut reasoning.** The flash design's arguments lean on JNL-3's physics in more places than the text says. Step 1 is where that's found, and the power-cut check, with cuts that leave lines changing in any direction, is what catches what step 1 misses.
- **Wear from retiring.** Each retire writes a header's lines once more; with many small sectors that adds up. Measured in step 3.
- **Real RRAM may behave worse than the model,** such as a cut write disturbing lines next to the one written. Only board tests settle it; the model can be widened then.
- **Read faults on torn lines** (Q5) could make a device that never starts, until the flash service handles them.

## 7. Not in this plan

- The nRF54L15 port itself: board, build, crypto with CRACEN. That's VM13's successor, once a board is chosen.
- Wear levelling beyond the log's ring and the spares' rotation.
- Other memories (FRAM, battery-backed RAM), which overwrite mode would probably also serve.

## 8. Progress

**2026-12-06:** plan agreed, with Q1 to Q5 as recommended. VM13 step 2 merged to main first (PR #15).

**Step 1, 2026-12-06: done, the design approved by the user.** `vm/journal.md` and decision V-61, on branch `overwrite-memory`. What changed from section 2's outline once every reliance on JNL-3's physics was traced:
- **Records are tied to their sector by XOR, not by a seeded CRC:** the CRC field is the record's own CRC XORed with the log header's CRC. A seeded CRC would have made a record written again in another sector (JNL-10) a different record, and broken the commit's Records CRC. Two headers of one layout differ only in a 32-bit field, so their CRCs always differ.
- **Old copies of a page are retired**, as flash erases them: at the checkpoint, and at recovery every other copy with a valid first confirmation. Step 1 first left them in place, but a new copy whose second confirmation was cut may read valid at one start and not at a later one, which would then take the old copy back. Retiring at recovery is what prevents it; retiring at the checkpoint too keeps parity with flash. A base sector's header and confirmation lines are written twice per use, so base sectors last about half a line's endurance, log sectors the whole of it.
- **Recovery settles three things (JNL-33):** log sectors without a valid header get a new one (a torn header could otherwise turn back into the old one, with records whose sequence numbers were reused); copies above the chosen one are retired, confirmed or not; and each log sector's log is ended by a *stop* record where it ends at an invalid record, so a torn commit can never turn valid later. A stop doesn't count as a record following the last commit (JNL-22 step 5).
- New rules: JNL-31 (the power-cut model), JNL-32 (retiring), JNL-33 (settling).

**Step 2, 2026-12-06: done.** The Python model in both modes (`src/cardlang/journal/journal.py`), a simulated overwrite memory (`flash.py`'s `OverwriteMemory`), and `journal_check.py` with two overwrite layouts.
- **The check got stronger** where the first version missed hazards. Breaking each settling rule on purpose passed at first, because a checkpoint always came before the next start and folded away whatever a changing line brought back. Now every recovery after a cut is followed at once by two clean starts, and on overwrite memory every cut point also runs with its lines scripted (old then new, new then old, random then new). Removing the stops, counting a stop as a following record, or untying records now fails the check.
- **Two settling rules stay defensive:** new headers for log sectors without a valid one, and retiring unconfirmed copies above the chosen one. Breaking either doesn't fail the check, and other rules seem to cover the cases found so far (sequence numbers below a page's Applied number are ignored). They're kept because they're cheap and write only after a cut. Retiring the old copy at the checkpoint is also covered by recovery's retiring, and is kept for parity with flash.
- **Figures:** all 8 layouts pass, 8,379 runs and about 1.55 million flash operations. The erase layouts' trace hashes changed, as expected from tying records to their sector. The C journal still passes the six erase layouts, now with the restarts; it fails the overwrite layouts until step 3.

**Step 3, 2026-12-06: done.** The C journal (`vm/c/journal/`) in both modes: `cl_flash` has a `kind` (`CL_ERASE_MEMORY`, `CL_OVERWRITE_MEMORY`), and on overwrite memory `erase` is NULL and never called.
- **Same as the model:** all 8 layouts of `journal_check.py` pass on C with the same trace hashes as the model, so both make the same writes and erases in the same order, cuts and failures included. The host HAL and the TF-M HAL say `CL_ERASE_MEMORY`, as before.
- **Size, for Cortex-M33 at `-Os`:** the journal's code grows from 8,862 to 10,092 bytes (+1,230), and its state, with the default maximums, from 5,924 to 5,988 bytes (+64: one header CRC per log sector). Retiring writes its zeros from the chunk buffer, not a table. The deepest stack is measured on TF-M in step 4.

**Step 4, 2026-12-06: done.**
- **CARDLANG_FLASH** reports the memory's kind as a fourth number of its INFO answer. `CARDLANG_TFM_OVERWRITE=ON` (`vm/tfm/build.sh`, a CMake option) makes the region act as overwrite memory, in 16-byte lines (`CARDLANG_FLASH_LINE`), with erase refused. AN521's emulated flash driver already writes over anything, so on QEMU that's all it takes.
- **The HAL** (`tfm_store.c`) gives the journal the kind, and no erase call on overwrite memory. The test-only erase of the whole region writes 0xFF over it there, 128 bytes at a time.
- **CI:** the TF-M workflow runs twice, as a matrix over `memory: [erase, overwrite]`.
- **Checks in WSL:** all six TF-M checks pass in both modes, on both firmwares; the overwrite builds were confirmed to have the option on.
- **Figures** (production build, `MinSizeRel`): the journal 10,138 bytes of code, the HAL 6,426, CARDLANG_FLASH 420 (416 on overwrite memory); the journal and its flash state 6,132 bytes of RAM. The deepest stack over `tfm_suite.py`: 1,560 bytes on erase memory, 1,552 on overwrite memory, of 8,192. `vm/tfm/README.md` still has the figures from before VM13 step 2 (journal 8,950, HAL 6,268, state 5,940, stack 1,424): step 5 updates them.

**Step 5, 2026-12-06: done.** `vm/tfm/README.md` describes `CARDLANG_TFM_OVERWRITE` and has the current figures: code 34,380 bytes (journal 10,138, HAL 6,426, CARDLANG_FLASH 420), the journal's state 6,132 bytes and the partition's RAM 60,588, the deepest stack 1,560, the applets' images 20,136 bytes, the secure image 161 KB of flash and 110 KB of RAM. `vm/c/README.md` and `vm/README.md` name both kinds of memory and JNL-1 to JNL-33. The guide doesn't describe the journal's memory, so nothing there changed. The study note `devel/notes/nrf54l-rram.md` (local) says what was done and what's left for the nRF54L15.

**VM14 is done.** What's left for real RRAM is the nRF54L15's own flash service and the board tests, with the port to that board.

**A desk check, 2026-12-06,** at the user's request, of the design against the model and the C code:
- **A C bug older than VM14,** on both kinds of memory: a copy written after a failed read-back names its original by log sector number and place, and C looked only in the first sector with that number. JNL-8 allows two sectors with one number; then C could count the original and the copy twice, and lose a committed transaction. The model was right. A forced case in `journal_check.py` showed C losing the transaction; C now looks in every sector with the number, and the case passes on both.
- **The spec:** JNL-15 credited only the new headers of JNL-33 for keeping old records away; a header that a cut left reading valid is covered by the stop right after it, which JNL-15 and JNL-33 now say. JNL-23's "at most one stop" per start is now a stop in each log sector whose log ended since the last start. JNL-22 step 3 names the copies it retires.
- **Checks:** all layouts on the model and C with the same hashes, both forced cases, the full suite, and the TF-M checks in both modes (deepest stack 1,560 in both).
