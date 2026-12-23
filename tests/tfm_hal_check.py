"""The HAL check (vm/c/test/hal_check.h) on the HAL of TF-M, on QEMU, against the host HAL's: the two reports must agree.

    python tests/tfm_hal_check.py <build folder of ports/tfm/upstream/build.sh> --host <ports/host build>/bin/hal_check

Needs qemu-system-arm and the C VM's build (ports/host/README.md). Not a row of run_checks: it runs in the TF-M workflow, on
Linux.
"""
import argparse
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
from cardlang.harness.tfm_bridge import Bridge   # noqa: E402

HAL_CHECK = 1


def lines(text):
    return [line.strip() for line in text.splitlines() if line.strip()]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build", type=Path)
    ap.add_argument("--host", type=Path, required=True, help="the hal_check program of the C VM's build")
    ap.add_argument("--qemu", default="qemu-system-arm")
    args = ap.parse_args()

    host = lines(subprocess.run([str(args.host)], check=True, capture_output=True, text=True).stdout)
    with Bridge(args.build / "spe" / "bin" / "bl2.axf", args.build / "ns" / "bin" / "tfm_s_ns_signed.bin",
                qemu=args.qemu, timeout=300) as card:
        status, out = card.call(HAL_CHECK)
    if status != 0:
        print(f"[FAILED] the HAL check on TF-M: status {status}")
        return 1
    tfm = lines(out.decode())

    failures = 0
    for i in range(max(len(host), len(tfm))):
        h = host[i] if i < len(host) else "(none)"
        t = tfm[i] if i < len(tfm) else "(none)"
        name = (h if h != "(none)" else t).split()[0]
        if h == t:
            print(f"[ok    ] {name}: {h.split(maxsplit=1)[1]}")
        else:
            print(f"[FAILED] {name}\n           host: {h}\n           TF-M: {t}")
            failures += 1
    print("ALL PASS" if not failures else f"{failures} FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
