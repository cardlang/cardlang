"""The speed of the crypto calls and of the applets' commands on a board, as the applets see it.

    python -I devel/measure/board_crypto.py calls <results.json>
    python -I devel/measure/board_crypto.py commands <results.json>
    python -I devel/measure/board_crypto.py compare <before.json> <after.json>

The board and its firmware, a test build, are as for tests/tfm_suite.py (CARDLANG_TFM_PORT, CARDLANG_TFM_RESET).

- calls: crypto-speed/program.card repeats one call in a command. A call's time is the slope between a few repetitions
  and many, less the empty loop's, so neither the serial line nor the command counts. It includes the VM's call, the HAL
  and the calls to TF-M's crypto service. The median of REPEATS slopes, and their spread. On a test build, random bytes
  and generated keys come from the test hooks' generator, so neither the chip's random numbers nor its key generation
  is measured.
- commands: each applet's own check runs with its commands timed. The serial line's time is taken off, from the bytes
  and the bauds, so what stays is about the device's, within a few milliseconds. Only commands that succeed count: a
  CTAP command by its status.
"""
import collections
import contextlib
import io
import json
import os
import runpy
import statistics
import sys
import time
from pathlib import Path

from cardlang import layout
from cardlang.harness import tfm_bridge as tfm

ROOT = Path(__file__).resolve().parents[2]
REPEATS = 5
LONG = 0.6                               # seconds the many repetitions should take
CALLS = {1: "empty loop", 2: "SHA-256, 32 bytes", 3: "SHA-256, 1 KiB", 4: "HMAC-SHA-256, 32 bytes",
         5: "AES-256-CBC, 16 bytes", 6: "AES-256-CBC, 1 KiB", 7: "AES-256-GCM, 1 KiB", 8: "HKDF-SHA-256, 32 bytes",
         9: "test generator, 32 bytes", 10: "ECDSA P-256 sign", 11: "ECDSA P-256 verify", 12: "ECDH P-256",
         13: "P-256 private key: import and delete"}
APPLETS = ("fido2", "device-vault", "piv")


def calls():
    card = tfm.build([ROOT / "devel/measure/crypto-speed/program.card"], None)
    card.install()
    card.session_start()

    def run(op, count):
        start = time.perf_counter()
        outcome = card.command([op, count >> 8, count & 0xFF], 16)
        elapsed = time.perf_counter() - start
        if outcome[0] != "ok":
            raise SystemExit(f"{CALLS.get(op, op)} x {count}: {outcome}")
        return elapsed

    run(0, 0)
    results = {}
    for op, name in CALLS.items():
        few, many = 1, 8
        while many < 40000 and run(op, many) - run(op, few) < LONG / 2:
            many *= 2
        slopes = [(run(op, many) - run(op, few)) / (many - few) for _ in range(REPEATS)]
        results[name] = {"us": statistics.median(slopes) * 1e6, "low": min(slopes) * 1e6, "high": max(slopes) * 1e6,
                         "count": many}
        print(f"{name:38} {results[name]['us']:10.1f} us   ({results[name]['low']:.1f} to {results[name]['high']:.1f}, x{many})", flush=True)
    return results


def label(applet, request):
    """A command's kind: CTAP's command byte, or the APDU's instruction."""
    if len(request) < 4 and applet != "device-vault":
        return "short"
    if applet == "fido2":
        return "CTAP %02X" % request[4] if len(request) > 4 and request[1] == 0x10 else "APDU %02X" % request[1]
    if applet == "piv":
        return "APDU %02X %02X %02X" % tuple(request[1:4])
    return "vault %02X" % request[0] if request else "empty"


def commands():
    times = collections.defaultdict(list)
    baud = int(os.environ.get("CARDLANG_TFM_BAUD") or tfm.DEFAULT_BAUD)
    original = tfm.TfmCard.command

    def timed(self, request, capacity):
        request = bytes(request)
        start = time.perf_counter()
        outcome = original(self, request, capacity)
        elapsed = time.perf_counter() - start
        answer = len(outcome[1]) if outcome[0] == "ok" else 0
        line = (len(request) + answer + 5 + 3 + 9 + 4 + 2) * 10 / baud + tfm.HEAD_PAUSE
        done = outcome[0] == "ok" and (current != "fido2" or outcome[1][:1] == [0])     # CTAP's status comes first
        times[current, label(current, request), done].append(elapsed - line)
        return outcome

    tfm.TfmCard.command = timed
    results = {}
    for current in APPLETS:
        text = io.StringIO()
        saved, sys.argv = sys.argv, ["check.py", str(ROOT), "--backend", "tfm"]
        try:
            with contextlib.redirect_stdout(text), contextlib.suppress(SystemExit):
                runpy.run_path(str(layout.at(ROOT).examples / current / "check.py"), run_name="__main__")
        finally:
            sys.argv = saved
        print(current, text.getvalue().strip().splitlines()[-1])
    for (applet, name, done), values in sorted(times.items()):
        if done:
            results[f"{applet}: {name}"] = {"ms": statistics.median(values) * 1e3, "max": max(values) * 1e3, "count": len(values)}
    for name, r in results.items():
        print(f"{name:32} median {r['ms']:8.1f} ms   longest {r['max']:8.1f} ms   n={r['count']}")
    return results


def compare(before, after):
    a, b = (json.loads(Path(p).read_text()) for p in (before, after))
    unit = "us" if "us" in next(iter(a.values())) else "ms"
    loop = [x["empty loop"][unit] if "empty loop" in x else 0 for x in (a, b)]
    for name in a:
        if name in b:
            x, y = a[name][unit], b[name][unit]
            if name != "empty loop":
                x, y = x - loop[0], y - loop[1]
            print(f"{name:38} {x:12.1f} {y:12.1f} {unit}   x{x / y:.1f}")


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "compare":
        compare(*sys.argv[2:])
    elif len(sys.argv) == 3 and sys.argv[1] in ("calls", "commands"):
        Path(sys.argv[2]).write_text(json.dumps({"calls": calls, "commands": commands}[sys.argv[1]](), indent=1))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
