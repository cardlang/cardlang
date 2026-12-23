# The CardLang VM on a PC

The C VM with a HAL for tests, and the shared library through which the test harness drives it. The deterministic generator, the cuts of the power and the keys kept in plain memory are for tests: this isn't a port to ship.

- `hal/`: the HAL.
- `cvm.c`: the shared library, which the harness loads as its backends `cvm` and `cvmj`.
- `hal_check_host.c`: the program that runs the HAL check (`vm/c/test/hal_check.h`) on this HAL.

## Building

With CMake 3.25 or later and any C11 compiler, from the repository root:

```bash
cmake -S ports/host -B ports/host/build
cmake --build ports/host/build
```

- **CMake picks the compiler:** MSVC on Windows with Visual Studio, and gcc or clang on Linux and macOS. The VM builds warning-free on all of them, which CI checks on every push with gcc, clang and MSVC.
- **An optimised build:** generators that build one configuration, such as Ninja and Make, build `Release` by default. Visual Studio's builds `Debug` unless you add `--config Release` to the build command. The tests pass with either.
- **The output:** `cvm.dll`, `cvm.so` or `cvm.dylib`, in `ports/host/build/lib/`, which the harness's `cvm` backend loads. The library must match Python's architecture, which is 64-bit almost everywhere: a compiler that targets 32-bit gives a library the harness cannot load, and it says so.
- **Mbed TLS:** the first configure downloads Mbed TLS 3.6.8, the LTS release archive (5.6 MB), from its GitHub releases into the build tree's `downloads/`, and checks it against the SHA-256 the release publishes. `-DCARDLANG_DOWNLOADS=<folder>` keeps it elsewhere, so that several build trees share one copy.

**A second build tree,** with another compiler, is named at configure time, and chosen with `CARDLANG_CVM_BUILD`:

```bash
cmake -S ports/host -B ports/host/build-clang -DCMAKE_C_COMPILER=clang -DCARDLANG_DOWNLOADS=ports/host/build/downloads
cmake --build ports/host/build-clang
```

Then set `CARDLANG_CVM_BUILD=ports/host/build-clang`, a path from the repository root, and the `cvm` backend and every tool use that build instead. Build trees other than `ports/host/build` are named `ports/host/build-*`, which git ignores.

## The HAL

`hal/` holds the HAL (`hal_host.h`), which the HAL on TF-M follows file by file:

| File | What it has |
|---|---|
| `host_storage.c` | The partitions, in RAM or in the journal, with atomic updates and transactions |
| `host_keys.c` | The key slots and the key calls |
| `host_crypto.c` | Inputs and results, and one-shot cryptography |
| `host_operations.c` | Multi-part cryptography |
| `host_random.c` | The deterministic generator and the other test hooks |

**Storage:** in RAM by default. `cl_host_use_journal` switches it to the journal over a simulated flash of 32 sectors of 4 KiB: one region per partition, holding the application's partition and a key map, so that keys commit with the data. In that mode every session start recovers the journal from the flash, as after a restart, and the commit hook (`interrupt_next_commit`) stops the flash right before the program that would commit, so a test's interrupted commit is a real power cut. The key map holds the key material itself, which only a host test HAL may do. The harness runs this mode as the `cvmj` backend.
