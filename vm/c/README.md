# The CardLang VM in C11

The product VM in portable C11. It's a library: a port in `ports/` gives it a HAL and builds it. The specification is in `vm/` (execution model, HAL, bytecode version 1, image format 1). The Python VM in `src/cardlang/pyvm/` is its working model, and runs the same images.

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

`include/` has the interfaces: `cl_vm.h`, which the platform calls, `cl_hal.h`, which a port implements, and `cl_hal_test.h`, the test hooks. `sources.cmake` lists the source files, for every build.

`test/` holds the HAL check (below), and `bench.card`, a benchmark.

The code follows [`vm/c-style.md`](../c-style.md). The C tests only have its layout.

## Building

On a PC, build `ports/host/` (`ports/host/README.md`), which adds a HAL and the library that the tests drive. A port's CMake project adds this folder with `add_subdirectory()`, or includes `sources.cmake` to compile the files itself, as the partition on TF-M does.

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

These figures come from cross-compiling for the targets. The VM also runs on a 32-bit target, a secure partition of Trusted Firmware-M on an emulated Cortex-M33, where it passes the same tests (`ports/tfm/README.md`, with the figures of the whole partition). It runs on hardware too, Nordic's nRF54L15.

**The HAL check** (`test/hal_check.h`) makes one fixed sequence of calls to every function of `cl_hal.h`, with the deterministic generator of the test hooks, and reports a hash of each section's results. Two HALs that agree on every section compute the same results. The `hal_check` program of `ports/host/` prints the host HAL's report, with its storage in the journal, and `tests/tfm_hal_check.py` compares it with the HAL on TF-M (`ports/tfm/README.md`).
