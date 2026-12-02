"""The harness's tests on the backend `tfm`, the C VM in a secure partition of TF-M on QEMU (vm/tfm/README.md): the
scenario corpus, each example applet's own check, and the example scenarios.

    CARDLANG_TFM_BUILD=<build folder of vm/tfm/build.sh> python -I tests/tfm_suite.py

A test passes if it exits with 0 and its last line is ALL PASS: some of them report failures only in their output. Not a
row of run_checks: it needs a Linux build of TF-M, with CARDLANG_TFM_TEST=ON, and runs in the TF-M workflow. It also
prints the most stack the partition used, in all of the tests.
"""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    tests = [["-m", "cardlang.harness.scenario", "."]]
    tests += [[p.relative_to(ROOT).as_posix(), "."] for p in sorted(ROOT.glob("examples/*/check.py"))]
    tests += [["tests/example_scenarios.py", "."]]
    failures = 0
    log = Path(tempfile.mkdtemp()) / "stack.txt"
    env = dict(os.environ, CARDLANG_TFM_STACK_LOG=str(log))
    for test in tests:
        start = time.time()
        r = subprocess.run([sys.executable, "-I", *test, "--backend", "tfm"], cwd=ROOT, capture_output=True, text=True,
                           encoding="utf-8", errors="replace", env=env)
        lines = (r.stdout + r.stderr).strip().splitlines()
        ok = r.returncode == 0 and bool(lines) and lines[-1] == "ALL PASS"
        name = test[1] if test[0] == "-m" else test[0]
        print(f"[{'ok    ' if ok else 'FAILED'}] {name}: {len(lines)} lines, {time.time() - start:.0f} s", flush=True)
        if not ok:
            print("\n".join("    " + line for line in lines[-30:]), flush=True)
        failures += not ok
    stacks = [tuple(map(int, line.split())) for line in log.read_text().splitlines()] if log.exists() else []
    if stacks:
        print(f"the partition's stack: at most {max(u for _, u in stacks)} of {stacks[0][0]} bytes, over {len(stacks)} runs")
    print("ALL PASS" if not failures else f"{failures} FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
