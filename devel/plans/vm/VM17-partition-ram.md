# VM17: Less RAM for the secure side

**Status: done on 2026-12-23** (section 5).

## 1. The goal

Whatever RAM the secure side takes, the customer's own firmware can't use. The goal is to take as little as we can, agreed with the user on 2026-12-23:

- the CARDLANG partition under 30 KB, and the whole secure side under 75 KB, in a build without the test calls;
- no feature removed, no applet slower, and every check still passes;
- the order is our RAM, then TF-M's, then the split of the chip's RAM. Flash is largely irrelevant, so nothing is done for it that complicates anything.

## 2. Where we were

A build without the test calls, optimised for size, with the device vault, FIDO2 and PIV:

| | Upstream TF-M | NCS |
|---|---|---|
| The CARDLANG partition | 60,588 | 60,588 |
| CARDLANG_FLASH | 1,792 | 1,792 |
| The crypto service | 38,636 | 29,424 |
| The rest of TF-M | about 13,600 | about 13,200 |
| **The secure side** | **114,652** | **105,000** |

On the nRF54L15, both builds gave the secure side 192 KiB of the 256, because the test build needed about 145. A build without the test calls had the same split.

## 3. What changes

1. **One set of work buffers.** Each applet slot had its own memory for inputs and results, 5,376 bytes. Only one applet runs at a time, and the partition wipes the memory after each call, so the store has one set for all of them.
2. **An arena of the size the applets need.** The build reads each image's SESSION and STACK sizes from its header, and generates the size of the arena and the number of slots. A test build has at least 4 KiB, for the images it loads: the largest program of the tests needs under 2 KiB.
3. **A smaller C stack,** 4 KiB instead of 8.
4. **TF-M's own stacks and buffers,** if measurements leave room.
5. **The split of the nRF54L15's RAM.** The secure side gets 80 KiB, and a test build 128 KiB, which is the platform's own split.

## 4. How the use of a stack or buffer is measured

On QEMU, from outside the firmware: a script runs beside each QEMU of `tests/tfm_suite.py` and of the HAL check, reads the secure RAM in the memory of its process, and keeps the deepest byte that isn't zero. It needs no change to the firmware. It only sees upstream TF-M, whose crypto is software; the NCS build, with CRACEN, runs only on the board.

## 5. Progress

All five steps are done, on 2026-12-23. Upstream's figures are for the Connect Kit.

| A build without the test calls | Before | After | Goal |
|---|---|---|---|
| The CARDLANG partition | 60,588 | 26,488 | 30,000 |
| The secure side, NCS | 105,000 | 70,888 | 75,000 |
| The secure side, upstream TF-M | 114,652 | 76,572 | 75,000, missed by 1.6 KB |
| The normal world's share on the nRF54L15 | 64 KiB | 176 KiB | |

A test build takes 111,400 bytes on NCS and 117,084 upstream, so TF-M's own split of 128 KiB is enough for it.

**TF-M's memory,** measured as in section 4, over 55 starts:

| | Size | Most used | What we did |
|---|---|---|---|
| The crypto library's heap | 12,288 | 5,676 | 8,320, as TF-M's medium profile |
| The crypto service's stack | 6,144 | 2,448 | nothing: TF-M's medium profile has even more |
| The storage service's stack | 1,824 | 912 | nothing |
| The crypto service's buffer for a call | 5,120 | all of it | nothing: it bounds what the normal world can send in one call too |

**NCS's settings stay as Nordic has them.** On the board, read through the debug probe after the HAL check, the applets' scenarios and the three applets' own checks, the crypto service used 1,672 bytes of its 8,192 of stack and 544 of its 8,320 of heap, and the storage service 2,472 of its 4,096 of stack. The first two could give about 8 KB more, but a product that turns on more algorithms would need them back, and the goal is met without them.

**A bug the board found: the split of upstream's build reached only the linker.** The C code of TF-M took the platform's `region_defs.h` before ours, so the code that programs the SAU and the MPC still opened everything from 128 KiB up to the normal world. With the old split of 192 KiB, that left the end of a test build's secure RAM, about 23 KB, open to the normal world. A build without the test calls ended below 128 KiB, so nothing of it was open, and NCS's build was right all along. With the new split, the normal world faulted on its own RAM and didn't start, which is how it showed. Now every file takes our header, and `build.sh` refuses a build where one doesn't.

**Checked:** every check of the PC and, in both memory modes, every TF-M check of CI on QEMU. A firmware without applets works, and one with too little RAM for the secure side doesn't link. On the Connect Kit, every check passes with both builds, NCS's and upstream's, each with and without the test calls.

