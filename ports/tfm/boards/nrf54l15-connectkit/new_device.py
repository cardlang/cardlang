"""Makes Makerdiary's nRF54L15 Connect Kit a new device, for CARDLANG_TFM_NEW_DEVICE (src/cardlang/harness/tfm_bridge.py).

    python ports/tfm/boards/nrf54l15-connectkit/new_device.py <build folder of ports/tfm/upstream/build.sh or
        ports/tfm/ncs/build.sh> [<flash file>]

It erases the whole chip, then writes the build's images, both sides', and the flash file, if there is one, over
CARDLANG_FLASH's region at 0x60000 (ports/tfm/upstream/build.sh), and leaves the chip stopped: its first start is the harness's
restart, whose frames the harness reads. It uses pyOCD, which must be on the path.

Everything is written in one load: once TF-M runs, pyOCD can't load anything (its flash loader doesn't start), and a
load, or the end of pyOCD's session, starts it. Only a mass erase through the chip's CTRL-AP works then.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

TARGET = ["-t", "nrf54l"]
FLASH_REGION = 0x60000


def pyocd(*args):
    if subprocess.run(["pyocd", *args, *TARGET]).returncode != 0:
        sys.exit("pyocd " + " ".join(args) + " failed")


def intel_hex(data, base):
    """The bytes as Intel HEX at the address base, without the lines that would only hold 0xFF, as erased."""
    def record(kind, address, payload):
        line = bytes([len(payload), address >> 8 & 0xFF, address & 0xFF, kind]) + payload
        return ":" + (line + bytes([-sum(line) & 0xFF])).hex().upper() + "\n"
    lines, upper = [], None
    for offset in range(0, len(data), 16):
        chunk = data[offset:offset + 16]
        if not chunk.strip(b"\xFF"):
            continue
        address = base + offset
        if address >> 16 != upper:
            upper = address >> 16
            lines.append(record(4, 0, upper.to_bytes(2, "big")))
        lines.append(record(0, address & 0xFFFF, chunk))
    return "".join(lines) + ":00000001FF\n"


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    build = Path(sys.argv[1])
    files = [build / "spe" / "bin" / "tfm_s.hex", build / "ns" / "bin" / "tfm_ns.hex"]
    merged = build / "zephyr" / "tfm_merged.hex"            # of ports/tfm/ncs/build.sh
    if merged.exists():
        files = [merged]
    missing = [str(p) for p in files if not p.exists()]
    if missing:
        sys.exit("not built: " + ", ".join(missing))
    with tempfile.TemporaryDirectory() as scratch:
        if len(sys.argv) == 3:
            text = intel_hex(Path(sys.argv[2]).read_bytes(), FLASH_REGION)
            if text.count("\n") > 1:                       # not all 0xFF, as the erase leaves it
                files.append(Path(scratch) / "flash.hex")
                files[-1].write_text(text, encoding="ascii")
        pyocd("erase", "--mass")
        pyocd("load", "--no-reset", "-O", "resume_on_disconnect=false", *map(str, files))


if __name__ == "__main__":
    main()
