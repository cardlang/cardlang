# VM16: The ports out of `vm/`

**Status: done on 2026-12-23,** with Q1 to Q6 as recommended, but for the check on the kit, which wasn't connected (section 9).

## 1. The goal

`vm/` holds the VM and nothing else. The storage journal, the PC port and the TF-M port move to a new top-level folder, `ports/`. Done means:

- the layout of section 3 is in place, and every document, tool, build file and workflow uses it;
- the C code compiles to the same machine code as before;
- every check that passed before passes after, on the PC, on QEMU and on the Connect Kit;
- `README.md`'s layout table names the TF-M port, which it doesn't today.

## 2. Where we are

`vm/` was laid out for a design and one C library. It now has four things in it:

| What | Where | Lines of code | The VM? |
|---|---|---|---|
| The VM's design documents, its C core and its interfaces | `vm/*.md`, `vm/c/src`, `vm/c/include` | 5,300 | yes |
| The storage journal | `vm/c/journal`, `vm/journal.md` | 3,050 | no: a library that includes no header of the VM's |
| The PC port, for the tests | `vm/c/hal-host`, most of `vm/c/test` | about 2,000 | no: one implementation of the HAL |
| The TF-M port | `vm/tfm` | about 4,100 | no: a product built from the VM and the journal |

Inside `vm/tfm`, `build.sh`, `patches/` and most of `platforms/` belong to the build with upstream TF-M, though nothing says so, and `ncs/` is the other build. The Connect Kit's two scripts, in `platforms/`, serve both.

## 3. The layout

```text
vm/
  README.md  decisions.md  execution-model.md  hal.md  bytecode.md  image-format.md  c-style.md
  c/
    README.md
    CMakeLists.txt          the VM as a library
    sources.cmake           its source files, for every build
    include/  src/
    test/                   hal_check.c, hal_check.h, bench.card
ports/
  README.md                 what a port is, and the ports there are
  journal/
    README.md               was vm/journal.md
    CMakeLists.txt  sources.cmake
    *.c  *.h                was vm/c/journal/
  host/
    README.md               building it, from vm/c/README.md
    CMakeLists.txt          the project to build on a PC
    hal/                    was vm/c/hal-host/
    cvm.c                   the library the harness loads, was vm/c/test/cvm.c
    hal_check_host.c        was in vm/c/test/
  tfm/
    README.md               the port on every platform
    partition/  hal/  include/       as now
    bridge/                 was ns/: bridge.c, bridge.h
    upstream/               the build with upstream TF-M
      build.sh  patches/
      ns/                   was ns/: CMakeLists.txt, uart_cmsis.c
      nrf54l15dk/           was platforms/nrf54l15dk/
      nrf54l15-connectkit/  was platforms/nrf54l15-connectkit/include/
    ncs/                    as now
    boards/nrf54l15-connectkit/
      README.md             the board section of today's vm/tfm/README.md
      new_device.py  reset.py
```

- **`hal_check.c` stays with the VM.** It tests the interface `cl_hal.h` declares, and every port runs it.
- **`ncs/boards/` stays where it is.** Zephyr looks for overlays there.
- **What doesn't move:** the design documents, the Python model of the journal (`src/cardlang/journal/`), the harness, `tests/`, `platform/`, and everything else at the top level. The documents define the VM, and `platform/` was decided in PR0 (R3).

## 4. Questions

The user took every recommendation on 2026-12-23.

| | Question | Recommendation |
|---|---|---|
| Q1 | Where the journal goes | **`ports/journal/`.** Only ports use it. A top-level `journal/` would show that it's a library of its own, but the name says little to a newcomer. Leaving it in `vm/c/` is the least work, and keeps the mix |
| Q2 | What to build on a PC | **`ports/host/`:** `cmake -S ports/host -B ports/host/build`. It includes the VM and the journal. The command in the documents and CI changes, and each checkout needs one new build. The alternative, building from `vm/c/`, would make the VM's build depend on a port |
| Q3 | `vm/.clang-format` and `vm/.clang-tidy` | **To the repository's root,** where editors find them for `vm/` and `ports/` alike. `c-style.md` stays in `vm/` |
| Q4 | `ns/` split into `bridge/` and `upstream/ns/` | **Yes.** `bridge.c` is the same in both builds. The UART and the CMake file are the upstream build's |
| Q5 | The board's instructions in a README of their own | **Yes,** in `boards/nrf54l15-connectkit/`. A second board then adds a folder, not a section. The speed tables stay in `ports/tfm/README.md`, with the other figures |
| Q6 | Something at the old paths | **No.** Nothing outside the repository is known to depend on them |

## 5. The steps

One branch and one pull request, with a commit per step. The checks that can run on the PC pass at each commit. A file moves and has its paths corrected in the same commit, which git still sees as a rename.

0. **Before the move.** The board section of `vm/tfm/README.md` and `vm/tfm/ncs/west.yml` are merged. Then the reference to compare with is recorded: the object files of the PC build, of both upstream firmwares (AN521 and the kit) and of the NCS firmware, the number of C files `tests/c_style.py` checks, and the counts of `tests/run_checks.py`.
1. **One list of sources.** `sources.cmake` for the VM and one for the journal, which the PC build and the partition's `CMakeLists.txt` include. Today both list the same 25 files. The order stays, so the link order does too.
2. **The journal and the PC port,** with `layout.py`, `cvm_backend.py`, `c_style.py`, `linkcheck.py`, `interpreter_check.py`, `cvm_measure.py`, `same_code.py`, `.gitignore`, `checks.yml`, and the two clang files (Q3).
3. **The TF-M port,** with `tfm_bridge.py`'s default build folder, the TF-M checks and `tfm.yml`.
4. **The documents:** the new READMEs, the split of `vm/c/README.md` and `vm/tfm/README.md`, the main README's layout table, a new row in `vm/decisions.md` (V-62) that updates the paths of V-11 and V-53, and the row in the VM plan of plans. Older plans and reports keep the paths they were written with, as `devel/README.md` says.
5. **Proof,** as in section 6.

## 6. How it's proven

- **The same machine code:** `same_code.py --objects` on the object files recorded in step 0 and those of the new layout, for each build.
- **The PC:** `tests/run_checks.py --require-cvm`, with the same counts as before.
- **QEMU:** every TF-M check, both memory modes, both firmwares. CI runs them on the pull request.
- **The kit:** the NCS build from the board's new README, then `tfm_hello.py`, `tfm_hal_check.py` and `tfm_suite.py`; and one start of the upstream firmware. With identical machine code, the rest needn't run again.

## 7. Risks

Three things could stop checking without failing, so each is looked at by hand:

- **`tfm.yml` runs only for the paths it lists,** `vm/c/**` and `vm/tfm/**`. Without `ports/**`, it would never run for a change to a port again.
- **`c_style.py` walks `vm/`.** Files that move out would drop out of the check unseen. It must still check the same files, 76 today.
- **`linkcheck.py` reads short paths,** such as `src/vm.c`, relative to `vm/c/`, and knows the top-level folders by `layout.TOP_LEVEL`. Both need `ports`.

Two more:

- **About 260 mentions** outside `devel/` name something in `vm/`, 168 of them in `vm/c` or `vm/tfm`. `linkcheck.py` finds stale ones in documents, Python, C, JavaScript and `.card` files, but not in shell scripts, CMake files, workflows, `prj.conf`, overlays or `package.json`. Those are searched by hand.
- **Existing build folders are left behind** in `vm/c/build` and must be built again in the new place. Deleting the old ones is up to whoever owns the checkout.

## 8. Not in this plan

- Any change to what the code does. Shrinking flash and RAM comes after, in the new places.
- The Python side, `tests/` and the scripts in `devel/`.
- Building NCS in CI.

## 9. Progress

**2026-12-23: the move is done,** on the branch `ports-folder`, whose first commit is the board section of the TF-M README, rather than a pull request of its own (the user's decision).

- **The same firmware, byte for byte:** the secure images of the four AN521 builds and of the two kit builds with upstream TF-M, and both NCS firmwares, are identical before and after. So are the non-secure images compared (three builds), and the machine code of all 33 object files of the PC build with gcc.
- **The PC:** `tests/run_checks.py --require-cvm` passes on Windows with MSVC, 78 rows with the same counts as before, plus the three new READMEs in the link check. The C style check still covers the same 76 files, and `vm/c/warnings.cmake` is the one file section 3 didn't foresee.
- **QEMU:** every TF-M check passes, in both memory modes, on both firmwares.
- **Not yet:** a run on the kit from the new paths. The firmware is the same, so what it would check is the two scripts in `boards/`, which moved without a change of what they do.
