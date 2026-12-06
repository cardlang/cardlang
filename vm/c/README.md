# The CardLang VM in C11

The product VM in portable C11, a host HAL, and a shared library through which the test harness drives it. The specification is in `vm/` (execution model, HAL, bytecode version 1, image format 1). The Python VM in `src/cardlang/pyvm/` is its working model, and runs the same images.

## The VM's sources

`src/` holds the VM, which is the same code on every target:

| File | What it has |
|---|---|
| `vm.c` | The entry points of `cl_vm.h`, the budget, and the HAL's statuses as traps |
| `image.c` | The loader's checks, and the function table |
| `interpreter.c` | The interpreter: a function for each instruction, or each family of them, and the loop |
| `memory.c` | Persistent storage, patterns and copies. The regions and the operand stack are in `memory.h`, inline, because every instruction uses them |
| `cells.h`, `byte_order.h` | The types and their cells, and little-endian numbers |
| `natives.c` | The native library's entry: `NATIVE` itself, the signatures of the calls of `card.*`, and the test-only catalog |
| `natives_keys.c` | `card.key` |
| `natives_one_shot.c` | One-shot cryptography: digests, MACs, signatures, key agreement, derivation and ciphers |
| `natives_multi_part.c` | Multi-part cryptography, and random bytes |
| `natives_codecs.c` | `card.cbor`, `card.tlv` and `card.der` |
| `native_views.c` | The views that the natives hand to the HAL, and the output that the native library writes itself |
| `identifiers.c` | The one identifier space of keys, operations and resources, and the table of operations |
| `cbor.c` | Canonical CBOR: heads, `skip` and `validate` |
| `tlv.c` | BER-TLV and DER: heads, `validate`, and the heads that DER writes |
| `utf8.c` | Whether bytes are UTF-8 text |
| `byte_source.c` | The bytes of a view one at a time, from memory or from persistent storage |
| `header_check.c` | That the public headers compile, and have the values the interface documents |

Each `.c` file has a header of the same name for the others. `vm_internal.h` has what the whole VM shares, `native_catalog.h` the numbers of the natives, and `native_result.h` what the native library's functions return.

`hal-host/` holds the host HAL (`hal_host.h`), which the HAL on TF-M follows file by file:

| File | What it has |
|---|---|
| `host_storage.c` | The partitions, in RAM or in the journal, with atomic updates and transactions |
| `host_keys.c` | The key slots and the key calls |
| `host_crypto.c` | Inputs and results, and one-shot cryptography |
| `host_operations.c` | Multi-part cryptography |
| `host_random.c` | The deterministic generator and the other test hooks |

`journal/` holds the storage journal (`cl_journal.h`, `vm/journal.md`), whose files share `journal_internal.h`:

| File | What it has |
|---|---|
| `cl_journal.c` | The public calls |
| `journal_flash.c` | The access to the flash |
| `journal_record.c` | The headers and records as bytes |
| `journal_layout.c` | What follows from the flash and the layout |
| `journal_log.c` | The log: its free sectors, and appending records |
| `journal_index.c` | The index of what the pages don't have yet |
| `journal_checkpoint.c` | Writing pages: checkpoints, and formatting a new region |
| `journal_recovery.c` | Recovery: what is in the region, and which copy of each page counts |
| `journal_replay.c` | Reading the log at a start |

`test/` holds `cvm.c`, the shared library through which the harness drives the VM, and the HAL check (`hal_check.c`), which `hal_check_host.c` runs on the host HAL.

The code follows [`vm/c-style.md`](../c-style.md). The C tests only have its layout.

## Building

With CMake 3.25 or later and any C11 compiler, from the repository root:

```bash
cmake -S vm/c -B vm/c/build
cmake --build vm/c/build
```

- **CMake picks the compiler:** MSVC on Windows with Visual Studio, and gcc or clang on Linux and macOS. The VM builds warning-free on all of them, which CI checks on every push with gcc, clang and MSVC.
- **An optimised build:** generators that build one configuration, such as Ninja and Make, build `Release` by default. Visual Studio's builds `Debug` unless you add `--config Release` to the build command. The tests pass with either.
- **The output:** `cvm.dll`, `cvm.so` or `cvm.dylib`, in `vm/c/build/lib/`, which the harness's `cvm` backend loads. The library must match Python's architecture, which is 64-bit almost everywhere: a compiler that targets 32-bit gives a library the harness cannot load, and it says so.
- **Mbed TLS:** the first configure downloads Mbed TLS 3.6.8, the LTS release archive (5.6 MB), from its GitHub releases into the build tree's `downloads/`, and checks it against the SHA-256 the release publishes. `-DCARDLANG_DOWNLOADS=<folder>` keeps it elsewhere, so that several build trees share one copy.

**A second build tree,** with another compiler, is named at configure time, and chosen with `CARDLANG_CVM_BUILD`:

```bash
cmake -S vm/c -B vm/c/build-clang -DCMAKE_C_COMPILER=clang -DCARDLANG_DOWNLOADS=vm/c/build/downloads
cmake --build vm/c/build-clang
```

Then set `CARDLANG_CVM_BUILD=vm/c/build-clang`, a path from the repository root, and the `cvm` backend and every tool use that build instead. Build trees other than `vm/c/build` are named `vm/c/build-*`, which git ignores.

## Rules

- **C11,** warning-free on every compiler: `/W4 /WX` for MSVC, and `-Wall -Wextra -Wpedantic -Werror` for the others.
- **Memory:** no dynamic allocation, no mutable globals (V-8), and no recursion (VEX-19).
- **Portability:**
  - fixed-width integer types;
  - multi-byte values decoded byte by byte, so the code does not depend on the host's endianness (V-13);
  - every `cl_status` checked.
- **No cryptography in the VM** (HAL-1). The host HAL uses Mbed TLS.

## Status

The VM is complete, and meets V-12: as the backend `cvm`, it passes every runtime test and both example applets' checks, and loads every compiled image. `tests/run_checks.py` runs all of it, and CI runs it with gcc and clang on Linux and MSVC on Windows.

- **The context,** `cl_vm`, is 252 bytes on 32-bit targets and 296 on 64-bit hosts, within V-2's 1 KiB.
- **Its C stack** is at most 856 bytes on Cortex-M4 and 904 on Cortex-M0+.
- **Its code** is 16.3 KB on Cortex-M4.

These figures come from cross-compiling for the targets. The VM also runs on a 32-bit target, a secure partition of Trusted Firmware-M on an emulated Cortex-M33, where it passes the same tests (`vm/tfm/README.md`, with the figures of the whole partition). It has not yet run on hardware.

**The storage journal** (`journal/`, `vm/journal.md`) keeps a HAL's partitions and keys on raw flash, or on memory written over in place such as RRAM and MRAM, with atomic updates, transactions and recovery after a power cut. It's a port of the Python model in `src/cardlang/journal/`, and `tests/journal_check.py --journal c` checks it the same way, through the test library: a power cut at every flash operation, on both kinds of memory, cuts during recovery, failed read-backs, and failing closed. The host HAL keeps its storage in RAM by default. `cl_host_use_journal` switches it to the journal over a simulated flash of 32 sectors of 4 KiB: one region per partition, holding the application's partition and a key map, so that keys commit with the data. In that mode every session start recovers the journal from the flash, as after a restart, and the commit hook (`interrupt_next_commit`) stops the flash right before the program that would commit, so a test's interrupted commit is a real power cut. The key map holds the key material itself, which only a host test HAL may do. The harness runs this mode as the `cvmj` backend.

**The HAL check** (`test/hal_check.h`) makes one fixed sequence of calls to every function of `cl_hal.h`, with the deterministic generator of the test hooks, and reports a hash of each section's results. Two HALs that agree on every section compute the same results. The build's `hal_check` program prints the host HAL's report, with its storage in the journal, and `tests/tfm_hal_check.py` compares it with the HAL on TF-M (`vm/tfm/README.md`).
