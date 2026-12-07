# VM13: CardLang on a real board, the FRDM-MCXN947

**Status: replaced by VM15 on 2026-12-06,** after step 2: the FRDM-MCXN947 was out of stock everywhere, and the user ordered an nRF54L15-DK. Planned the same day, when the user chose NXP's MCX N947.

## 1. The goal

The CARDLANG partition runs on real silicon, not only on QEMU. Done means:

- both firmwares, the test build and the build without test calls, run on the FRDM-MCXN947;
- the TF-M checks that run on QEMU today pass on the board: `tfm_hello.py`, `tfm_hal_check.py`, `tfm_applets.py`, `tfm_suite.py`, `tfm_production.py` and `tfm_restart.py`;
- the crypto service uses the chip's EdgeLock Secure Enclave (ELS) for AES, AES-GCM, ECC P-256 and random numbers;
- the figures in `vm/tfm/README.md` are measured on the board too, including speed, which QEMU can't give.

QEMU's MPS2 AN521 stays the platform CI runs on. The board is a second platform, checked by hand.

## 2. Where we are

**What is tied to QEMU and AN521 today:**

- `vm/tfm/build.sh` builds for `arm/mps2/an521` only.
- `src/cardlang/harness/tfm_bridge.py` starts QEMU itself. It loads `bl2.axf` and the signed image at AN521's addresses, talks to the bridge over QEMU's standard input and output, and restarts the machine through QEMU's control protocol, QMP. Every TF-M check goes through it.
- `vm/tfm/partition/flash/cardlang_flash.c` places the journal's region after the platform's NV counters, using `flash_layout.h`'s names, and reports `TFM_HAL_FLASH_PROGRAM_UNIT` as the program unit.

**What the board brings** (TF-M 2.3.1's `nxp/frdmmcxn947` target, and NXP's documents):

- **Core and memory:** a 150 MHz Cortex-M33 with TrustZone (the chip has two cores; TF-M's target runs on one, as a single-core platform), 2 MB of flash and 512 KB of SRAM.
- **Flash geometry:** sectors of 8 KB, not AN521's 4 KB. The hardware programs 16-byte phrases, but the CMSIS flash driver reports 128 bytes as its program unit, because NXP's ROM API wants page-aligned writes. `flash_layout.h` sets `TFM_HAL_FLASH_PROGRAM_UNIT` to 8 KB, a whole sector, which the journal can't use: the service has to report the driver's unit instead.
- **TF-M:** an upstream target, with or without BL2. Its UART is an LPUART, reached through the board's MCU-Link probe as a virtual COM port.
- **Hardware crypto:** an upstream PSA crypto driver for ELS and the public-key engine, `MCUX_PSA_CRYPTO_DRIVER_ELS_PKC`. It's off by default, and needs NXP's `els_pkc` library from the MCUXpresso SDK next to Mbed TLS.
- **Tamper:** 8 active and passive tamper pins; voltage, temperature, light and clock tamper detection; analog and digital glitch detectors; an Intrusion and Tamper Response Controller (ITRC). PSA Certified Level 3. Not used by this plan (section 7).

## 3. Questions

| | Question | Recommendation |
|---|---|---|
| Q1 | With BL2 (MCUboot) or without | **With BL2,** as on AN521: the applets are trusted because the image is, through secure boot |
| Q2 | How to flash and reset the board | Decided in step 1, from what works with MCU-Link on Windows and on WSL: NXP's LinkServer, pyOCD, or J-Link with MCU-Link's J-Link firmware |
| Q3 | Where the checks run: Windows, or WSL with the board passed through (usbipd) | Decided in step 1. TF-M builds in WSL today; the board's serial port and probe are easiest from Windows |
| Q4 | A serial-port library for the harness (pyserial), which would be a new development dependency | To ask the user before step 4. Without it, the harness needs its own serial code for Windows and Linux |
| Q5 | Where `els_pkc` comes from, and its licence | To check before step 5. Like Mbed TLS, it would be fetched by the build at a pinned version, not committed |
| Q6 | How a restart is made on the board, for `tfm_restart.py` | A reset through the probe. Power cuts during commits stay the test hook's, as on QEMU |

## 4. How it's proven

- **The journal, before it meets the board:** `tests/journal_check.py` gets configurations with the board's ratio of program unit to sector, 128-byte units in large sectors, on the model and on the C journal, with a power cut at every flash operation. The board's real geometry (8 KB sectors, 32 of them) is checked for space and RAM: records padded to 128 bytes take more of the log.
- **On the board:** the same six TF-M checks as on QEMU, through a serial transport in the harness. Each step ends with those that the step makes possible passing.
- **Hardware crypto:** the same checks again with the ELS driver on, plus the HAL check comparing the board's report with the host HAL's, so the hardware gives the same results as Mbed TLS in software.
- **CI** stays on QEMU, and keeps checking the code shared by both platforms.

## 5. The steps

1. **A plain TF-M on the board.** Build TF-M 2.3.1's own regression tests for `nxp/frdmmcxn947`, flash them, and read the log over MCU-Link's virtual COM port. Settle Q1 to Q3, and write down the commands.
2. **The journal on the board's geometry.**
   - `journal_check.py` configurations with large program units, on the model and in C.
   - `cardlang_flash.c` reports the flash driver's own program unit and sector size (its `GetInfo`), not `TFM_HAL_FLASH_PROGRAM_UNIT`.
   - The region's place in the N947's flash, after the secure and non-secure images and TF-M's own areas: 32 sectors of 8 KB is 256 KB, which must fit with BL2's two image slots, or the region gets fewer sectors.
   - The journal's RAM with 8 KB sectors, measured.
3. **The build for the board.** `vm/tfm/build.sh` takes the platform (AN521 by default, `frdmmcxn947` as the other), and so does the TF-M workflow's documentation. The partitions' memory (the 16 KiB arena, the 8 KiB stack) is checked against the N947's RAM map, and the bridge uses the board's LPUART.
4. **The harness on a serial port.** A second transport in `tfm_bridge.py`: frames over a serial port, a restart through the probe, and the log kept as on QEMU. The six TF-M checks take a board option. All of them pass on the board, on both firmwares.
5. **Hardware crypto.** The ELS driver on, with `els_pkc` fetched by the build. The checks again, the HAL check comparing with the host HAL, and the speed of each crypto call measured with and without it. Whether the device's hardware unique key and attestation key should come from ELS (`USE_ELS_PKC_HUK`, `USE_ELS_PKC_IAK`) is decided here.
6. **The end.** `vm/tfm/README.md` gets a section for the board: how to build, flash and check, and its figures, including the time of FIDO2's makeCredential and getAssertion and of the vault's sign and seal. The article notes are updated.

Each step ends with its checks passing, and is committed through a branch and a pull request when the user asks.

## 6. Risks

- **The 128-byte program unit.** Every record and confirmation takes at least 128 bytes, so the log fills sooner and checkpoints come more often. If that costs too much, the journal could use the hardware's 16-byte phrases through NXP's flash driver directly, rather than the ROM API's alignment; that would be a change to the flash service, decided when the figures are known.
- **The ELS driver upstream.** It's off by default, and its build file still prints a debug message, which suggests it's less used than the software path. It may need fixes, which would go upstream to TF-M.
- **Tools on Windows and WSL.** Flashing and the serial port may need the board passed into WSL, or the checks split between the two.
- **Hardware isn't in CI.** A change that breaks only the board would be found only when someone runs the checks on it. Step 6 documents how.

## 7. Not in this plan

- **Tamper response:** configuring the tamper pins, the sensors and the ITRC, and what a tamper event erases. That needs the full reference manuals, which are behind NXP's login, and is a plan of its own.
- **Installing applets in the field,** possibly through GlobalPlatform.
- **Other boards,** and running the checks on hardware in CI.

## 8. Progress

**Step 1, 2026-12-06: half done.** TF-M 2.3.1's own regression tests build for `nxp/frdmmcxn947` with BL2, in WSL with the toolchain the QEMU builds use, with no change to TF-M. Flashing them and reading the log wait for the board, and with them Q2 and Q3.

**Step 2, 2026-12-06: done, except what needs the board.**
- **The journal takes 128-byte units.** `CL_JOURNAL_MAX_UNIT` is 128, up from 64. The journal's state grows by 128 bytes on every platform: its largest record and its chunk of a page each by 64.
- **The HAL takes its unit from the flash.** It used 8-byte units and refused a flash whose unit doesn't divide 8. Now the journal's unit is 8 bytes when the flash's is 1, 2, 4 or 8 bytes, as on AN521, and the flash's own when that's larger and a multiple of 8, as the N947's 128 bytes. The page's header and confirmations, for the number of sectors needed, are rounded to that unit as the journal rounds them.
- **The flash service reports the driver's own unit,** from its `GetInfo`, not `TFM_HAL_FLASH_PROGRAM_UNIT`. On AN521 both are 1. On the N947 the first is 128 bytes and the second 8 KB, a whole sector, which TF-M's own storage uses.
- **The power-cut check has a layout with 128-byte units:** 297 runs with a power cut at every flash operation pass on the model and on the C journal, and both do the same 41,067 flash operations, by their hash.
- **The region fits.** With BL2, TF-M's own areas on the N947 end at 0x12C000: BL2, two slots each for the secure and non-secure images, protected storage, internal trusted storage and the NV counters. The journal's 32 sectors of 8 KB end at 0x16C000, in 2 MB. The three applets need about 11 of them.
- **The checks:** the full run, and on QEMU both firmwares with all of their TF-M checks. The partition's deepest stack went from 1,424 to 1,488 bytes, since the journal's chunk of a page, on the stack, holds a 128-byte unit.
- **Left for the board:** whether TF-M's security attribution lets the CARDLANG_FLASH partition read that region through the driver, and the journal's speed with 128-byte records.

