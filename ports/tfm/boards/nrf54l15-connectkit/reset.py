"""Restarts the nRF54L15 on Makerdiary's nRF54L15 Connect Kit through its interface MCU's shell, for CARDLANG_TFM_RESET.

    python ports/tfm/boards/nrf54l15-connectkit/reset.py <the shell's serial port, such as COM8>

The kit's interface MCU has two serial ports: the nRF54L15's UART, and its own shell, whose `reset nrf54l15` restarts
the chip. A restart through the debug probe (pyocd reset) works too, but the console then misses what the chip prints
first, the bridge's ready frame with it: the interface MCU seems not to pass the UART on while it serves the probe.
"""
import sys
import time

import serial


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    with serial.Serial(sys.argv[1], 115200, timeout=1) as shell:
        shell.write(b"\r")
        time.sleep(0.2)
        shell.reset_input_buffer()
        shell.write(b"reset nrf54l15\r")
        shell.flush()
        time.sleep(0.3)


if __name__ == "__main__":
    main()
