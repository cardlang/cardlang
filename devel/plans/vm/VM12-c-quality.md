# VM12 — C code quality: converting the C code to the coding rules

Planned 2026-12-04. The rules are in `vm/c-style.md`, agreed with the user the same day. The user agreed to the plan the same day. Steps 1 to 6 are done (§8).

## 1. The goal

All C code follows `vm/c-style.md`, and tools keep it that way. **It does exactly what it did before.** No behaviour, no stored or transmitted format and no limit changes. A fault found on the way gets a commit of its own.

## 2. Where we are

Measured on 2026-12-04:

| | |
|---|---|
| C files, headers and tests included | 22, with 6,067 lines. In the new layout, at 100 columns, 9,445 |
| Lines over 120 columns | 81 |
| Names of one or two letters, loop counters aside | about 1,600 places, TF-M's files not counted |
| Functions over 50 lines, once laid out | 15 of about 375 |
| Functions with blocks nested more than two deep | 21 |
| Functions over the complexity guideline of 25, TF-M's files not counted | 6: `recover` 263, `run` 250, `cbor_validate` 45, `checkpoint` 36, `utf8_ok` 33, `cl_vm_load` 28 |

**What the code must not lose,** on Cortex-M4 with clang at `-Os`:

| | Bytes |
|---|---|
| The VM: `vm.c` and `natives.c`, code | 16,984 |
| The journal, code | 10,992 |
| The VM's deepest stack, from `cl_vm_command` | 856 |
| The journal's deepest stack, from `cl_journal_open` | 4,256 |

`devel/measure/cvm_measure.py` measures them, and the speed. **The journal's stack is too large:** opening it takes about half of the TF-M partition's 8 KiB, because `recover` keeps 3,384 bytes of tables in local variables. CS-32 asks for less, so step 4 should bring it down.

## 3. Decisions

| # | Question | Decision |
|---|---|---|
| Q1 | The tools | **`clang-format` and `clang-tidy` from PyPI,** as development dependencies at fixed versions. They're small wheels with the LLVM programs, under the Apache 2.0 licence, for Windows and Linux: about 2 MB, and 28 to 45 MB. Nobody needs an LLVM installation |
| Q2 | How a change is proven harmless | **By comparing the machine code** wherever it can be (§4) |
| Q3 | The layout | **All files at once, in one commit** that does nothing else. The commit goes into `.git-blame-ignore-revs`, so `git blame` skips it |
| Q4 | What comes after | **One module at a time,** each reviewed by the user. The first is a small pilot |
| Q5 | What the conversion may cost | **Code size: at most 3% more. Stack: at most 5% more. Speed: at most 5% less.** Each over the whole VM. Whatever goes over is shown to the user with the reason |
| Q6 | The interpreter loop | **Measured before it's decided** (step 6). It's the one place where splitting can cost speed and stack |

## 4. How a change is proven

Each module is converted in two kinds of commits:

1. **Nothing but text:** layout, names, named constants, comments, the order of declarations. The compiled code must be **byte for byte the same**, apart from the names of symbols. A trial showed that this works: after clang-format, `vm.c`, `natives.c` and `cl_journal.c` compile to the same Cortex-M4 code as before, and so does the journal with a function and all fields of one group renamed.
2. **Structure:** functions split, nesting removed, files divided. Here the machine code may change, so the tests decide. The size, the stack and the speed are measured.

A commit is never both. A reviewer can then skim the first kind, and read the second.

**The tests** are the full run before each commit, with the journal's power cuts for the journal, and the TF-M checks for everything the partition uses.

## 5. The work

1. **The tools.**
   - `.clang-format` (Zephyr's, with 120 columns) and `.clang-tidy`.
   - `tests/c_style.py`, a quick row of `run_checks`: the format, the guidelines, names, constants, and our own rules for macros, comments and typedefs. Files that aren't converted yet are in a list, and a file that's in the list without need is an error, so the list can only get shorter.
   - `devel/measure/same_code.py`: compares the machine code of two versions of a file, for Cortex-M4 and Cortex-M0+.
   - `cvm_measure.py` learns the journal, and can compare two results.
2. **The layout of every file** (Q3), proven by the machine code. TF-M's files are compared with Arm's toolchain.
3. **The pilot: CBOR.** It moves from `natives.c` into a file of its own. It's only about 100 lines, but they have everything that's wrong: single letters, magic numbers, and two functions over the complexity guideline. The corpus, FIDO2 and the device vault test it. **The user judges the result before anything else is converted,** and the rules are corrected if they turn out wrong.
4. **The journal.** The best-tested code there is, and `recover` is the worst function but one. It becomes about four files: the flash and the record formats, the log, checkpoints and recovery, and the public calls. The struct's fields get names; the Python side declares the public structs again for cffi and changes with them.
5. **The rest of the native library,** divided by topic: the table of natives, keys, cryptography, and BER-TLV with DER.
6. **The VM.** First the memory access, the loader and the entry points. Then the interpreter, where the opcodes become an enum. Three versions of the loop are measured: every instruction in the `switch`, the longer ones in functions, and all of them in functions. The clearest one within Q5 wins. A check compares the enum with the Python side's table, so the two can't drift apart.
7. **The host HAL and the HAL on TF-M.** They follow each other on purpose, so they're converted side by side, and the HAL check compares them.
8. **The TF-M partitions and the bridge,** then the C tests.
9. **The end:** the list of unconverted files is gone, `vm/c-style.md` says that the rules hold, the READMEs describe the new files, and the figures in `vm/tfm/README.md` are measured again.

Each step ends with its checks passing, and is committed when the user asks.

## 6. Risks

- **A changed behaviour that no test sees.** Text-only commits rule it out for most of the change. The structural ones are small and separate, and the differential checks help: the same corpus runs on the interpreter, the Python VM and the C VM.
- **`recover` and the interpreter are hard to split well.** They come after the pilot and the easier parts, when the rules have been tried.
- **A great deal of changed lines at once.** No other work on the C code should be open at the same time.
- **Different versions of the tools** would lay code out differently. They're pinned, and CI uses the same ones.

## 7. Not in this plan

- **Sharing code between the two HALs.** They have much in common, but that's a change of design.
- **The Python code's quality,** and faults that aren't about style.

## 8. Progress

**Step 1, 2026-12-04: done.**
- **The tools:** clang-format and clang-tidy 23.1.4, from PyPI, as development dependencies.
- **`tests/c_style.py`** is a quick row of `run_checks`. All 22 files are in its list, for the layout and for the rules. A listed file is checked too, and fails the check once it has nothing left to fix. Two samples test the checks themselves, one with no finding and one with a function for each rule.
- **What turned out differently:** clang-tidy counts the blocks inside `TRY` as nesting, so we count it ourselves. Its check of conditions doesn't work for C, so CS-28 is left to the reader. It can't see TF-M's headers, so TF-M's files get only our own checks until steps 7 and 8.
- **`devel/measure/same_code.py`** compares a commit with the working tree, for Cortex-M4, Cortex-M0+ and the host. Laying out every file of `vm/c` left the code the same. It accepts renames and lists them, and it finds a changed constant and a changed table. For TF-M's files it compares two folders of object files.
- **`cvm_measure.py`** has the journal and finds new source files by itself, and `--compare` shows two results side by side. The speed is now the best of 400 runs. Before, two identical runs differed by up to 38%, and now by less than 2%.

**Step 2, 2026-12-04: done.** Every C file of `vm/` has its layout, in one commit. The machine code is the same as before, according to `same_code.py`: for `vm/c` on Cortex-M4, Cortex-M0+ and the host, and for all of our object files in both TF-M firmwares, built with Arm's toolchain. The check's list now only excuses files from the rules, and the layout is checked everywhere. The code looks worse in some places, such as the opcode names that now stand after their `break`. The later steps clean those up.

**Step 3, 2026-12-04: done. The user accepted the pilot's style by asking for step 4.**
- **A safety net first.** `tests/cbor_check.py` compares every `card.cbor` call of the C VM with the Python reference, on about 64,000 random calls in 2 seconds. The old code passed it unchanged. 14 mistakes put into the new code, one at a time, were all caught.
- **The text-only part** gave the CBOR code in `natives.c` its names and constants, with the same machine code.
- **The structure:** `cbor.c`, `utf8.c` and `byte_source.c`, each with a header, and `native_result.h` for what the native library's functions return. `natives.c` went from 1,266 to 980 lines. None of the new files needs an exception from the rules.
- **The three hard functions.** `cbor_validate` became a struct with the state of the check and nine short functions. `utf8_ok` became a table of the well-formed characters, as the Unicode Standard lists them, and four short functions. `cbor_read_head` became five.
- **What it costs:** nothing so far. The VM's code is 3.4% smaller on Cortex-M4 (16,402 bytes) and 2.4% on Cortex-M0+, with 40 bytes more read-only data for the table. The deepest stack is the same on Cortex-M4 and 24 bytes more on Cortex-M0+ (2.7%). The interpreter's machine code hasn't changed.
- **The speed must be measured back to back.** The laptop's own speed differs far more from hour to hour than the code does.
- **The calls of `card.cbor` in `natives.c`** only changed where they use the new files. They're converted with the rest of that file in step 5.

**Step 4, 2026-12-04: done.** The journal is rewritten in nine files of 135 to 413 lines, and two headers. All of them follow the rules with no exception.

- **The proof isn't the machine code here.** Nearly every function was split, so there was no separate commit for names. Instead, the old and the new code must do the same to the flash. `journal_check.py --trace` hashes every program and erase, with addresses and bytes, over runs with power cuts, cuts during recovery and failed read-backs. The old C code, the new one and the Python model agree.
  - 21,179 runs with 5,198,464 flash operations: the same.
  - The coverage showed what these runs don't reach: wrong calls, layouts that aren't allowed, and damaged regions. A differential fuzzer, kept outside the repository, gave both libraries the same of each. In 57,600 rounds with about 3 million calls, every status, every byte read and every flash operation was the same.
- **One difference is known, and can't occur on a device.** If two log sectors have the same number, because one was copied over another, the old code could lose a committed transaction that the new one keeps. Numbers are never used twice.
- **The fuzzer also found two faults in the first version of the new code,** which the power-cut tests had passed. Both only showed with a copied log sector. In one, open entries were removed by their tag alone, which took committed ones with them. Now nothing that works on an open transaction touches a committed entry.
- **The stack:** the deepest, from `cl_journal_open`, went from 4,256 to 952 bytes on Cortex-M4, and from 4,368 to 1,072 on Cortex-M0+. Recovery gathers transactions in the index instead of in a table, picks each page's copy while it reads the headers, and keeps sets of log sectors as bits.
- **The code** is 5.5% smaller on Cortex-M4 (10,392 bytes) and 11.2% on Cortex-M0+. The journal's state needs 576 bytes less, because it has no buffer for reading back any more. An update of 256 bytes is read back in 9 reads instead of 1. All the other counts of reads are the same.
- **The public layout's fields** have whole names now (`partition_count`, `partition_sizes`, `staging_size`), and the HALs and the Python side changed with them.
- **Dead code:** `exclude` and `has_exclude` in the journal's state were never set.

**Step 5, 2026-12-05: done.** The native library is in eight files of 103 to 292 lines, with four new headers. All of them follow the rules with no exception.

- **A safety net first.** `tests/natives_check.py`, a row of the full run, compares every `card.*` call of the C VM with the Python VM's, in 40 random sessions of 150 calls, about 15 seconds. A small program, `tests/testdata/natives/program.card`, makes any call from the bytes of a request. The calls use keys of the right types, and signatures and ciphertexts from earlier answers, so that every call succeeds sometimes, and whole multi-part operations run, with a new operation of the same identifier after them. On the old code, mistakes put in one at a time were caught, except three that the HAL checks a second time.
- **The text-only part** gave `natives.c` its names and constants: the native numbers became an enum, and the signatures a table by name. The machine code is the same on Cortex-M4 and Cortex-M0+.
- **The structure:**
  - `natives.c` keeps `NATIVE` itself, the signatures and the test-only catalog. The families are `natives_keys.c`, `natives_one_shot.c`, `natives_multi_part.c` and `natives_codecs.c`.
  - `native_views.c` has the views that go to the HAL, and `cl_emit`. `identifiers.c` has the identifier space and the table of operations. `tlv.c` has BER-TLV and DER, like `cbor.c`.
  - Each native is a function of its own. It reads its arguments in the order of its signature, and an input or output view carries its cells with its descriptor.
  - The macro `HAL_OUT`, with its hidden locals, became two functions, `cl_open_output` and `cl_close_output`.
- **What it costs:** the VM's code is 1.3% larger on Cortex-M4 (16,616 bytes) and the same on Cortex-M0+. The deepest stack is 8 bytes less on Cortex-M4 and the same on Cortex-M0+. The first version cost 8% of code and 9% of stack: a native called from two places in its family isn't put into the family's frame, and an argument cursor passed between files can't be folded into fixed places. Now each native is called from one place, and each family keeps its own cursor.
- **The checks:** the full run, and on TF-M both firmwares with all of their checks: the partition is called, the applets' scenarios and the suite of 41 tests pass, and both builds restart. The partition used at most 1,640 of its 8,192 bytes of stack.
- **On the new code,** 13 mistakes were put in, one at a time. The natives check caught 12. The last one only changes the test-only catalog, which the conformance tests run.
- **The check of the rules** no longer counts the local that each `TRY` hides. clang-tidy did, so a native with four views was over the guideline for locals, although a reader sees ten. `good.c` has a sample.

**Step 6, 2026-12-05: done.** `vm.c` is now six files and three headers. All of them follow the rules, with one exception: the dispatch's `switch`, which has a case for each opcode, is longer than the guideline.

- **A safety net first.** `tests/interpreter_check.py`, a row of the quick run, makes images directly, without the compiler: 2,000 random programs, in about 1.5 seconds, with every instruction, operands at the edges, and the traps that come from them. Each runs on the Python VM and the C VM, and every outcome, response and budget used must be the same. A command ends by copying its locals, the session and the persistent storage into the response, so those are compared too. It also gives the loader 960 broken images, one or two checks failing in each, and the first check that fails must be the status. And the C VM's opcodes must have the names and numbers of `isa.py`. Mistakes were put in one at a time: in the old code, an earlier version of the check caught 22 of 23. In the new code, the check caught 24 of 25. In both, the last one can't change anything that a compiler emits.
- **The text-only part:** the opcodes are an enum, and the helpers, the loader and the constants have names. The machine code is the same.
- **The structure:** `vm.c` keeps the entry points, the budget and the HAL's statuses as traps. `image.c` is the loader, its checks in their order, as functions. `memory.c` has persistent storage, patterns and copies. `interpreter.c` is the interpreter. `cells.h` has the types and their cells, and `byte_order.h` the little-endian numbers, written once. The native library uses `byte_order.h` too.
- **What a split costs in C.** The compiler only puts a function in line from its own file. Moving the memory out of the interpreter's file made the VM 10% slower on the host, because a frame's load no longer went straight to the stack. So the operand stack, the budget's charge, and the loads and stores of the interpreter are inline in their headers. The rest of the VM calls `cl_read` and `cl_write` as functions, because their code in line in every native cost 5% of code. The table of type widths had to be `static` again: as an `extern`, the compiler didn't know that `LDFW` reads 4 bytes, and called `memmove`.
- **The three versions of the loop** (Q6), on the same code otherwise:

| | Code, Cortex-M4 | Cortex-M0+ | Stack, Cortex-M4 | Cortex-M0+ | Speed, clang on the host | Speed, MSVC |
|---|---|---|---|---|---|---|
| A: every instruction in the `switch` | +1.8% | +0.3% | +0.9% | +0.9% | +5.6% | −7.7% |
| **C: a function for each instruction, which the compiler puts in line** | **+2.7%** | **+0.3%** | **−3.8%** | **+2.6%** | **+25%** | **−25%** |
| C, with every function called | +8.8% | +4.8% | −7.5% | −10.3% | −5.2% | |

The figures are against the code before this step, and the speed against it too, back to back. C is the clearest, and within Q5 on the compilers that build for devices. B, the longer instructions in functions, compiles to the same code as C, because the compiler puts each function that's called once in line.
- **The checks:** the full run, and on TF-M both firmwares with all of their checks. The partition used at most 1,504 of its 8,192 bytes of stack.
- **MSVC** builds the host library on Windows, and doesn't put C's functions in line as clang does: the benchmark is 25% slower with it. Only the tests on Windows run on that library.

**Step 7, 2026-12-05: done.** Each HAL is now five or six files and a header that they share, and the two follow each other file by file. All of them follow the rules, with one exception in each: `cl_hal_aead` has the 9 parameters that `cl_hal.h` gives it.

- **A safety net first.** The natives check has a second row, `cvmj`, with the host HAL's storage and keys in the journal, so that both of its modes are compared with the Python VM. The HAL check compares the HAL on TF-M with the host HAL, section by section.
- **The text-only part:** the fields, parameters and constants have names, in both HALs and in `cl_hal.h`. The machine code is the same on the host, and for every object file of both TF-M firmwares. `same_code.py` now numbers the names of the sections that GCC gives functions and tables, which change with a function's name.
- **The structure:**
  - The host HAL: `host_storage.c`, `host_keys.c`, `host_crypto.c`, `host_operations.c` and `host_random.c`, with `host_internal.h`.
  - The HAL on TF-M: the same five as `tfm_*.c`, and `tfm_store.c` for the store, its flash and the install record, with `tfm_internal.h`.
  - The long functions became steps: an AEAD call's body and its end, a cipher's run, a signature's end, and the scalar reduction's shift, comparison and subtraction.
- **clang-tidy checks the HAL on TF-M now.** It's compiled with Mbed TLS's PSA headers and two small stand-ins for TF-M's own, in `tests/testdata/c-style/tfm/`.
- **What it costs:** nothing. The HAL on TF-M is 6,268 bytes in the smallest firmware, 48 less than before, and 12,849 in the test build, 2,196 less. The VM's code hasn't changed.
- **The checks:** the full run, and on TF-M both firmwares with all of their checks. The partition used at most 1,416 of its 8,192 bytes of stack.
- **The public structs' fields** in `cl_hal.h` (`ptr`, `len`, `cap`, `ctx`) keep their names until step 8, with the bridge and the tests that use them.

**Step 8, first half, 2026-12-05: done.** The TF-M partitions, the bridge and their headers follow the rules with no exception. The C tests, `cl_vm.h` and the public structs' fields are the second half.

- **The text-only part:** names, named constants and comments above their code, in `cardlang_partition.c`, `cardlang_flash.c`, `bridge.c`, `cardlang_tfm.h` and `applets.h`. The generated table of applets is `CARDLANG_APPLETS` now. The smallest firmware has the same machine code. In the test build, `start_applets` has `r8` and `fp` swapped, and the same code otherwise: GCC chose its registers by the order of the globals' names. `identity_of` first read its applet through a pointer, which changed the code, so it indexes the table as before.
- **The structure:** `start_applets` loads each applet with `load_slot`. `call_applet` hands SELECT, COMMAND and the test calls to functions of their own. The bridge's loop calls `drain` and `call_partition`, and both services' loops test their signal and get their message in one condition.
- **clang-tidy checks all of TF-M's code now,** with stand-ins for the headers of TF-M, CMSIS's drivers and the platform.
- **What it costs:** nothing. The three files are the same size in the smallest firmware, and 12 bytes smaller in the test build.
- **The checks:** the quick run, and on TF-M both firmwares with all of their checks. The partition used at most 1,424 of its 8,192 bytes of stack.

**Step 8, second half, 2026-12-05: done.** The user decided that the C tests only keep their layout: `hal_check.c` alone had about 390 findings, nearly all short names and the numbers of its test inputs, and naming those wouldn't make the check clearer. `c_style.py` excuses `vm/c/test/` from the rules for good (`LAYOUT_ONLY`), and `vm/c-style.md` says so. The fields `ptr`, `len`, `cap` and `ctx` of the HAL's views keep their names too, also by the user's decision: the rules accept them, and renaming them would touch about 20 files and the Python side.

- **`cl_vm.h`:** its comments stand above their code, each struct member has its own line, and the four entry points are `CL_ENTRIES`. The operation table is `operations` and the resource area `operation_area`, in the VM's code too. `cl_vm_load`'s definition names its parameter `config`, as the header does.
- **`header_check.c`** pins the values that the interface documents, so its numbers stay as they are, in a marked exception.
- **The proof:** the machine code is the same on the host, Cortex-M4 and Cortex-M0+, and the full run passes.
- **No file is in `NOT_YET` any more.** Step 9 removes the list.

**Step 9, 2026-12-05: done, with one question open.** The list of unconverted files is gone from `c_style.py`: every file follows the rules, and the C tests only have to be laid out. `vm/c-style.md` says so, and the READMEs name every file of the VM, the journal, the HALs, the tests and the partitions.

- **The figures of `vm/tfm/README.md`,** measured again in the smallest firmware: the journal is 180 bytes smaller, the HAL 48, and its state 552 bytes. The partition's deepest stack went from 4,696 to 1,424 bytes, mostly from the journal's recovery.
- **The open question: GCC.** With Arm's GCC, optimised for size, the VM is 15,525 bytes, 9.0% more than the 14,242 before this plan: 7.4% more for the interpreter, the loader and the memory, and 11% for the native library. That's over Q5's 3%. The steps measured the code with clang for Cortex-M4, which stayed within it. GCC doesn't inline across the new files, and gives each file its own copy of the inline functions in the headers. The firmware's code as a whole is 3.3% larger, 33,032 bytes against 31,977.
- **An experiment: link-time optimisation.** With `-flto` for the partition alone, the linked secure image of the smallest firmware is 154,940 bytes of code instead of 156,462: 1,522 less, more than the 1,055 that the plan added. It wasn't kept: it changes the build, and needs its own run of the TF-M checks.
