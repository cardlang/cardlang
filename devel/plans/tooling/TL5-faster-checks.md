# TL5 — Faster checks: a quick run and a full run

Planned 2026-12-03, at the user's request: the checks take so long that they slow development down. The user agreed to it the same day. All of its steps are done (§10).

## 1. The goal

Two ways to run the checks:
- **a quick run,** after each edit, in about 10 seconds;
- **a full run,** before each commit, in under a minute. It checks everything it checks today.

## 2. Where the time goes

Measured on 2026-12-03 on the development machine, Windows on a 12-core laptop processor, with a copy of `run_checks` that times each row. The same run can take twice as long from one time to the next on this machine, so the figures show proportions, not exact times.

**`run_checks` has 67 rows and takes 341 seconds, one row after another:**

| Rows | Seconds | Share |
|---|---|---|
| `card_check.py`, on `pyvm` and on `cvm` | 179 | 52% |
| `journal_check.py`, on the model and on the C journal | 39 | 11% |
| `fido2/check.py`, on four backends | 45 | 13% |
| `fido2_client_check.py`, on two backends | 12 | 4% |
| The other 57 rows | 66 | 19% |

**Four causes:**

1. **Nothing runs in parallel.** Every row is a process of its own already.
2. **`card_check.py` waits for a timeout of 60 seconds, on each backend.** That's about a third of the whole run, and it's a fault in the check (§3).
3. **The same programs are compiled again and again.** `card_check.py` compiles an applet 45 times in one run. The grammar's recognizer alone takes about 30% of that check's time.
4. **The test-only P-256 inverts numbers the slow way:** `pow(x, P - 2, P)` takes 72 µs, and `pow(x, -1, P)`, which gives the same result, 7 µs.

**On GitHub,** running every check takes 255 to 263 seconds on each of the three compilers. The TF-M workflow takes 371 seconds. Of that, 130 are `tfm_suite.py`, which runs one QEMU after another, and 78 are the two firmware builds.

**On the development machine,** a commit that touches the partition also meant both TF-M builds from scratch and every TF-M check, besides the full run.

## 3. A fault found on the way

`card_check.py` has a check that `tap()` takes the card out of the reader and puts it back. It calls `tap` with 0.3 seconds, but the link only looks for a removed card every 0.5 seconds, so it can miss the tap altogether. The check then waits for the connection to close, for 60 seconds, and takes the timeout for a closed connection, because Python's timeout is an `OSError` like the one it expects. **So the check can pass when the tap did nothing.**

A real tap lasts 1 second, so users aren't affected unless the link is busy with a command for longer than that. Both sides need a fix: the check must tell a timeout from a closed connection, and `tap()` must put the card back only once the link has let go of it.

## 4. Decisions

| # | Question | Decision |
|---|---|---|
| S1 | How the quick run is chosen | **`run_checks.py --quick`.** Without the option it stays the full run, so nobody runs less than before by accident. CI runs the full one |
| S2 | What the quick run has | **The language, the compiler and the VMs,** with checks that take a second or two (§5). Each row of the table says whether it's quick. A new row is in the full run only, unless it says otherwise |
| S3 | When to run which | **Quick after each edit, full before each commit** |
| S4 | TF-M on the development machine | **Only for a change to `vm/tfm/` or to the C code it uses,** with an incremental build and the checks that the change concerns. CI builds from scratch and runs everything on each push. Any other change relies on CI for TF-M |
| S5 | How many rows at a time | **8 at most, and no more than the machine has processors;** `--jobs` changes it. With 12 or 16 the full run was slower than with 8 |
| S6 | Whether to make the checks themselves smaller | **No.** The full run keeps every check, backend and random sequence it has. Only repeated work and waiting go |

## 5. What the two runs have

**Quick:**
- the front end's checkers on all conformance tests, the grammar, and the typer;
- the specification's, the profile's and the links' consistency;
- `poscheck`, `debug_check`, `semantic_check`, the extension's static checks and the guide's reference;
- every valid program compiled, and loaded in the C VM;
- the runtime scenarios on all four backends, and `restart_check`;
- the FIDO2, PIV and device vault checks on `cvm`, the vault's on `pyvm` too, and the example scenarios on `cvm`.

**Only in the full run:**
- the virtual card (`card_check`), python-fido2's client, and the storage journal's power cuts;
- the examples on the other backends;
- `clc`, the language server, the debug adapter, the guide's examples, the test crypto, and `check_state`.

**What quick can miss:** a fault in the journal that its scenarios on `cvmj` don't reach, in the card's transport, or in the editor tools. After a change to one of those, run its own check as well. `run_checks.py <name>` does that (§6, step 1).

## 6. The work

1. **The runner:** rows in parallel, `--quick`, `--jobs`, and names as arguments, so that `run_checks.py journal` runs the rows whose names contain it. Results are printed in the table's order, as now, each with its time. The last line has the total, and says which run it was. A quick run ends with `QUICK CHECKS PASSED`, so it can't be taken for a full one.
2. **The tap fault** (§3), with a check that fails if the tap does nothing.
3. **The repeated work:** the faster inverse in the test P-256, and a cache of compiled images in the harness, for one process, keyed by the sources' contents and the options. The compiler itself gets no cache, so the checks of the compiler still compile every time.
4. **The journal check in several rows.** It checks five layouts on each journal, and one of them takes about half of the time. No sequence is removed.
5. **`tfm_suite.py` in parallel,** several QEMUs at a time.
6. **CI:** the Checks workflow runs the full run in parallel with no change of its own. Its jobs' times before and after go into this plan.
7. **Documentation:** `tests/README.md`, with both runs and when to use each, and the places that name `run_checks`.

Steps 1 and 2 give most of it, and each step can be committed on its own.

## 7. What to expect

A prototype outside the repository did steps 1 to 4 and ran every row. Nothing failed, in any of its runs.

| | Now | Prototype |
|---|---|---|
| Full run | 341 s | 40 to 45 s, with 6 to 8 at a time |
| Full run, in parallel and nothing else | | 132 s |
| Quick run | none | 10 to 12 s, with 4 to 8 at a time |
| Quick run, without step 3 | | 16 s |

**On GitHub** the gain will be smaller, since its machines have fewer processors. Steps 2 and 3 help there just as much. The TF-M suite's gain isn't measured yet.

## 8. Risks

- **Checks that disturb each other in parallel.** The prototype showed none: they use ports and temporary folders of their own. A check that needs the machine to itself can be marked to run alone.
- **Timeouts on a loaded machine.** The card's and the debugger's checks wait for other processes. Their limits are 20 seconds and more, and held in the prototype.
- **A cache that hides a fault.** It lives for one process, and its key is everything the compiler is given.
- **A quick run that's trusted too much.** The full run stays the rule before a commit, and CI runs it on every push.

## 9. Not in this plan

- **Choosing checks by what changed.** It would need a map from files to checks that stays right. With a full run under a minute, it isn't worth it yet.
- **A faster grammar recognizer.** It would also speed up `clc` and the editor, and it's the largest cost left. It's the authority on syntax, so it deserves a plan of its own.

## 10. Progress

**Step 1, 2026-12-03: done.** `run_checks.py` runs its rows in parallel, and has `--quick`, `--jobs`, `--list`, and names. The quick run has 44 of the 67 rows and takes 11 seconds. The full run takes 139 seconds instead of 341, nearly all of it waiting for `card_check.py`, and every row passes the same number of tests as in a sequential run. The slowest rows start first.

The runner used to report a failed test as a crash of the checker as well, and to count it up to three times. It now counts each failed test once.

**Step 2, 2026-12-03: done.** The stand-in reader tells a timeout from a closed connection, and with that the old tap check failed. `tap()` now waits until the link has closed the connection, and counts its time from there. A new check taps the card during a command that takes longer than the tap. Before the fix, such a tap was lost for users too, for example while the debugger was stopped in an applet. The same mistake about timeouts was in two other checks, of `clc card` and of the debug adapter, whose taps did work.

**Step 3, 2026-12-03: done.** `compiler.compile_image` gives the image of `compile_files`, and keeps it for the process. The Python VM's card, the C VM's and `tfm`'s use it. `clc` and the checks of the compiler still call `compile_files`, which compiles every time. The test P-256 and ECDSA use Python's own modular inverse, and agree with `cryptography` on 305 scalars. With steps 1 to 3, the full run takes 49 to 61 seconds and the quick run 6 to 13, over two runs of each. The journal's model is now the row that everything else waits for.

**Step 4, 2026-12-03: done.** `journal_check.py --part I/N` does every N-th run of each layout, so the rows take about the same time, which one row per layout would not. The model has four rows and the C journal two. With the runs replaced by a recorder, the parts did exactly the runs of the whole, once each, for 2, 3, 4 and 7 parts. The slowest row, `card_check.py`, now starts first. Run in turn, three times each, the full run took 68 to 69 seconds before this step and 41 to 52 after it.

**Step 5, 2026-12-03: done.** `tfm_suite.py` runs up to 8 tests at a time, and each runtime test of the corpus is one of its own. On the development machine it takes 65 seconds instead of 149, over the same 48 runs of QEMU. With 4 at a time it takes 70, so the rest is mostly the applets' own checks, each of which uses one QEMU after another. A test must now also report at least one PASS, so that a name that matches nothing can't pass. The other TF-M checks passed too, with the image reuse of step 3.

**Step 7, 2026-12-03: done** with each step: `tests/README.md` has both runs and when to use each, and says when to run the TF-M checks.

**Step 6, 2026-12-03: done.** Seconds on GitHub, from one run before (8d48d08) and one after (dd19ed7). Its machines run 4 rows at a time:

| | Before | After |
|---|---|---|
| Checks: running every check, on gcc, clang and MSVC | 255, 255, 263 | 34, 34, 38 |
| Checks: the whole job | 282, 283, 315 | 67, 71, 97 |
| TF-M on QEMU: `tfm_suite.py` | 130 | 78 |
| TF-M on QEMU: the whole job | 371 | 267 |

**What's left in the TF-M workflow** is mostly two builds from scratch, 72 seconds, and the checks that aren't in the suite.
