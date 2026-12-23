"""Starts TF-M with the CARDLANG partition on QEMU and calls it through the bridge (ports/tfm/README.md).

    python tests/tfm_hello.py <build folder of ports/tfm/upstream/build.sh>

Needs qemu-system-arm, or a board with the firmware on it (CARDLANG_TFM_PORT, src/cardlang/harness/tfm_bridge.py),
where the build folder isn't read. Not a row of run_checks: it runs in the TF-M workflow, on Linux.
"""
import argparse
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
from cardlang.harness.tfm_bridge import Bridge, HELLO, PING   # noqa: E402

PSA_ERROR_NOT_SUPPORTED = -134


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build", type=Path)
    ap.add_argument("--qemu", default="qemu-system-arm")
    args = ap.parse_args()
    bins = [args.build / "spe" / "bin", args.build / "ns" / "bin"]
    bl2 = next((p for p in (b / "bl2.axf" for b in bins) if p.exists()), None)
    image = next((p for p in (b / "tfm_s_ns_signed.bin" for b in bins) if p.exists()), None)
    if not os.environ.get("CARDLANG_TFM_PORT") and not (bl2 and image):    # a board has its firmware already
        sys.exit(f"no bl2.axf and tfm_s_ns_signed.bin in {args.build}")

    failures = 0
    def check(name, ok, detail=""):
        nonlocal failures
        print(("[ok    ] " if ok else "[FAILED] ") + name + ("" if ok else ": " + detail))
        failures += not ok

    with Bridge(bl2, image, qemu=args.qemu) as card:
        status, out = card.call(PING, b"hello")
        check("ping answers", status == 0 and out == HELLO + b"hello", f"status {status}, {out!r}")
        status, out = card.call(PING, b"")
        check("an empty ping", status == 0 and out == HELLO, f"status {status}, {out!r}")
        status, out = card.call(99, b"x")
        check("an unknown call is refused", status == PSA_ERROR_NOT_SUPPORTED, f"status {status}")
        status, out = card.call(PING, b"again")
        check("the partition still answers", status == 0 and out == HELLO + b"again", f"status {status}, {out!r}")
    print("ALL PASS" if not failures else f"{failures} FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
