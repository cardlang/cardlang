# The ports

A port runs the CardLang VM on a platform. The VM (`vm/`) is a library: it leaves storage, keys, cryptography and randomness to a HAL (`vm/hal.md`, declared in `vm/c/include/cl_hal.h`), and the transport to the platform's main loop, which calls it through `vm/c/include/cl_vm.h`.

| Folder | What it is |
|---|---|
| [`tfm/`](tfm/README.md) | **Trusted Firmware-M,** for microcontrollers with TrustZone-M: the VM in a secure partition that holds several applets. It runs on QEMU and on Nordic's nRF54L15. Each board has its instructions in `tfm/boards/`. The guide's page [CardLang on TF-M](https://cardlang.github.io/cardlang/vault-shell/) shows it in a browser |
| [`host/`](host/README.md) | **A PC, for the tests:** a HAL over Mbed TLS, and the library through which the test harness drives the VM |
| [`journal/`](journal/README.md) | **The storage journal,** not a port but a library for them: atomic updates, transactions and recovery after a power cut, on raw flash, RRAM or MRAM. It needs nothing of the VM's |

**A new port** needs a HAL and a main loop. The HAL check (`vm/c/test/hal_check.h`) runs one sequence of calls on it, and its report must match the one of the HAL in `host/`. The files to compile are listed in `vm/c/sources.cmake` and `journal/sources.cmake`.

The C code follows [`vm/c-style.md`](../vm/c-style.md).
