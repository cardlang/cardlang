# Checks

`run_checks.py` runs the repository's checks, several at a time. There are two runs. **After an edit, the quick one,** which takes about ten seconds and covers the language, the compiler and the VMs:

```bash
uv run python -I tests/run_checks.py --quick
```

**Before a commit, the full one.** CI runs it on every push:

```bash
uv run python -I tests/run_checks.py
```

The quick run has the language's checkers, the compiler, the runtime scenarios on every backend, and the example applets on the C VM. It leaves out the virtual card, the storage journal's power cuts, `clc`, the language server, the debug adapter, the guide's examples, and the applets on most of the other backends. After a change to one of those, run its checks too. Any words given as arguments choose the rows that have one of them in their command, and `--list` shows every row:

```bash
uv run python -I tests/run_checks.py journal cvmj
```

`--jobs` changes how many rows run at a time, which is 8 at most by default. With more, the full run was slower.

The runs on the C VM need it built first, with `cmake -S ports/host -B ports/host/build` and `cmake --build ports/host/build` (`ports/host/README.md`). Without it, they are skipped and counted as skipped; `--require-cvm` makes them required, as CI does on every push.

It prints one line per run, with the number of tests that passed and the time it took, and exits non-zero on any failure. A run of all the rows ends with `ALL CHECKS PASSED`, and the quick run with `QUICK CHECKS PASSED`. A new row is in the quick run only if the table marks it `QUICK`, which is for checks that take a second or two. A single check runs on its own with `uv run python -I tests/<check>.py .`, or, for a module of the package, `uv run python -I -m cardlang.<module> .`.

**The checks of the VM on TF-M** aren't part of either run, because they need a Linux build of TF-M (`ports/tfm/README.md`). CI builds it from scratch and runs all of them on every push that can affect them. Run them yourself after a change to `ports/tfm/`, or to the C code it uses.

## What it runs

**The definition, through the reference checkers.** Each front-end module of `cardlang.front` runs its chapter's conformance tests (`lexcheck`, `typecheck` and the rest, up to `pltcheck`). `pltcheck` also runs the full chain over every valid test and each chapter's invalid tests. `cardlang.front.grammar` derives every test, and the design notes' code blocks, from Annex A. The package's README describes the checkers.

**The definition itself:**

| Check | What it checks |
|---|---|
| `speccheck.py` | The specification's consistency: rule tags and sources, references, compile-error classes and trap kinds, tables, grammar fragments, the B.12 checklist, Annex D's links and coverage, and the index's counts |
| `profilecheck.py` | The Base Profile: its rule numbering, the `CardError` table, `base-types.card`, and the API catalog |
| `linkcheck.py` | Links, anchors and file paths in every document and source file, and that only `cardlang.layout` builds paths into the repository |

**Running programs:**

| Check | What it checks |
|---|---|
| `cardlang.interp.interp` | The runtime conformance tests on the reference interpreter |
| `cardlang.harness.scenario` | The same tests on the Python VM and on the C VM, built with MSVC and with clang, and on the C VM with its storage in the journal on a simulated flash (`--backend cvmj`) |
| `cardlang.compiler.typer` | The typer types every valid, runtime and example program |
| `compile_all.py` | Every program compiles, and on the C VM every image loads |
| `check_state.py` | All of the Python VM's state is in its context, within 1 KiB |
| `debug_check.py` | Debug information: lines, variables, globals and traps, and that it never changes the code |
| `examples/*/check.py` | Each example applet, checked independently of its own logic, on every backend |
| `example_scenarios.py` | Every example scenario passes, on every backend |

**The tools:**

| Check | What it checks |
|---|---|
| `poscheck.py` | Diagnostics: valid programs are clean, and every error has its code at a position |
| `c_style.py` | The C code against [`vm/c-style.md`](../vm/c-style.md), with clang-format, clang-tidy and checks of its own, and those checks against two samples in `testdata/c-style/`. The C tests only have to be laid out. `--show FILE` prints every finding in a file, and `--fix-layout FILE` lays it out |
| `card_style.py` | The applets of `examples/` against [`language/style.md`](../language/style.md), with the compiler's lexer and checks of its own, and those checks against two samples in `testdata/card-style/`. `--show FILE` prints every finding in a file |
| `cbor_check.py` | The C VM's CBOR against the reference in `src/cardlang/platform/testcbor.py`: every `card.cbor` call on random items, whole and damaged, from the request and from persistent storage |
| `interpreter_check.py` | The C VM's interpreter against the Python VM's: generated images with every instruction, operands at the edges and the traps that come from them. Every outcome, response and budget used must be the same, and so must the opcodes' names and numbers |
| `natives_check.py` | The C VM's native library against the Python VM's: random sessions of `card.*` calls, made by `testdata/natives/program.card`, with keys, operations and earlier answers as data. Every payload, output and error must be the same |
| `restart_check.py` | The storage fingerprint changes with the shape of the stored data and nothing else, and an installed application resumes after a restart |
| `clc_check.py` | `clc`: check, build, disassemble and run, and that the compiler refuses an invalid program |
| `lsp_check.py` | The language server, through a scripted editor session |
| `semantic_check.py` | Semantic colouring, against a pinned sample in `testdata/`, and completion |
| `dap_check.py` | The debug adapter: breakpoints, stepping, the stack, variables and traps. Two applets in one session, and a card session against a stand-in vpcd, where a host's command stops at a breakpoint and the host gets its answer after continuing |
| `fido2_client_check.py` | The FIDO2 example against Yubico's python-fido2, through the virtual card. Its client registers and authenticates and its server verifies the result. Then come both PIN protocols, a wrong PIN, a PIN change, and a reset. With pyscard installed (`uv sync --group reader`), python-fido2's own PC/SC device runs too |
| `reader_check.py` | The security key behind vsmartcard's virtual reader and the system's PC/SC service, driven by python-fido2 over PC/SC and by OpenSC (`piv-tool`, `pkcs11-tool`), across a restart of `clc card`. It needs a reader, so `run_checks` leaves it out, and the *Virtual reader* workflow runs it on Linux |
| `crypto_check.py` | The test-only crypto against `cryptography` on random inputs: AES-GCM and AES-CBC with both key sizes, and every GCM tag failing after a change |
| `journal_check.py` | The storage journal's model (`ports/journal/README.md`) on a simulated flash: random sequences replayed with a power cut at every program and erase, and again during recovery, failed read-backs, and failing closed. `run_checks` shares its runs among several rows, with `--part`. Larger runs: `--seeds` and `--ops`. With `--journal c`, it checks the C journal (`ports/journal/`) the same way. `--trace` adds a hash of every flash operation, to prove that two versions of the journal do the same |
| `tfm_hello.py` | Not in `run_checks`: boots TF-M with the CARDLANG partition on QEMU and calls it through the bridge (`ports/tfm/README.md`). It needs a Linux build of TF-M, and runs in the TF-M workflow |
| `tfm_hal_check.py` | Not in `run_checks`: runs the HAL check (`vm/c/test/hal_check.h`) on the HAL of TF-M, on QEMU, and compares its report with the host HAL's. It runs in the TF-M workflow |
| `tfm_applets.py` | Not in `run_checks`: compiles applets' images for the firmware, and runs their scenarios in the CARDLANG partition on QEMU. It runs in the TF-M workflow, with the device vault, FIDO2 and PIV |
| `tfm_suite.py` | Not in `run_checks`: the scenario corpus, each example applet's check and the example scenarios on the backend `tfm`, the C VM in TF-M's partition on QEMU, several at a time. It runs in the TF-M workflow |
| `tfm_production.py` | Not in `run_checks`: checks a TF-M firmware built without the test calls, on QEMU from blank flash. It runs in the TF-M workflow |
| `tfm_restart.py` | Not in `run_checks`: checks on QEMU that installed applets keep their data and keys over a restart, refuse to be installed again, and hand their data only to versions that store the same, and what security resets, fatal failures and power cuts during an install leave. It runs in the TF-M workflow, on both builds |
| `tfm_boot_session.py` | Not in `run_checks`: checks on QEMU that the normal world can't reset an applet whose session the secure side runs, the device vault with its PCRs. It runs in the TF-M workflow, on a build of its own |
| `tfm_shell.py` | Not in `run_checks`: types the commands of the shell on the device vault (`ports/tfm/shell/README.md`) and checks the answers, on QEMU or on a board. It verifies the signatures, tries each attack, cuts the power in the middle of several changes, and compares what `journal` shows with QEMU's flash. With `--fuzz`, it also sends malformed calls. It runs in the TF-M workflow, on three builds |
| `vault_shell_browser_check.py` | Not in `run_checks`: goes through the guide's page about TF-M in a real browser. It starts the emulated device, types each block of commands and checks the answers, asks for a new device, and then opens the playground. It runs in the guide's workflow, in Chromium, Firefox and WebKit |
| `journal_mutants.py` | Not in `run_checks`: puts known flaws back into the journal's model, one at a time, to see whether `journal_check.py` catches them |
| `card_check.py` | The virtual card: APDU parsing, the ISO 7816 transport on an echo applet, state files, the link to vpcd and `clc card`, and the FIDO2 and PIV example checks replayed as APDUs |
| `editors/vscode/check_extension.py` | The extension's grammars, keywords and scenario steps match the language; its uv pin covers every platform, and its bundle lists only files that exist |

## Generators

Two scripts write the specification's generated parts. Run them after adding tests or rules; `speccheck.py` fails until they agree.

| Script | What it writes |
|---|---|
| `coverage.py` | Annex D §D.3, the rule coverage matrix: for every rule, the tests that cite it, else tests that exercise it, else the reason no test can check it. It fails if a rule has none of them |
| `rule_index.py` | The index of rules in `language/spec/00-index.md` |
