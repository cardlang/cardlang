"""The harness's tests on the backend `tfm`, the C VM in a secure partition of TF-M on QEMU (ports/tfm/README.md): the
scenario corpus, each example applet's own check, and the example scenarios.

    CARDLANG_TFM_BUILD=<build folder of ports/tfm/upstream/build.sh> python -I tests/tfm_suite.py [--jobs N]

Each test starts QEMUs of its own, so several run at a time: as many as there are processors, and at most 8, or N. A test
passes if it exits with 0, its last line is ALL PASS, and it reports at least one PASS: some of them report failures
only in their output. Not a row of run_checks: it needs a Linux build of TF-M, with CARDLANG_TFM_TEST=ON, and runs in the
TF-M workflow. It also prints the most stack the partition used, in all of the tests.
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from cardlang import layout

ROOT = Path(__file__).resolve().parents[1]


def run(test, env):
    """One test: whether it passed, its output's lines, and its seconds."""
    start = time.monotonic()
    r = subprocess.run([sys.executable, "-I", *test, "--backend", "tfm"], cwd=ROOT, stdin=subprocess.DEVNULL,
                       capture_output=True, text=True, encoding="utf-8", errors="replace", env=env)
    lines = (r.stdout + r.stderr).strip().splitlines()
    ok = r.returncode == 0 and bool(lines) and lines[-1] == "ALL PASS" and any(l.startswith("PASS") for l in lines)
    return ok, lines, time.monotonic() - start


def main():
    ap = argparse.ArgumentParser(description="The harness's tests on the backend tfm.")
    ap.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1), help="tests at a time (default: %(default)s)")
    args = ap.parse_args()
    # The applets' checks take the longest, so they start first. Each runtime test of the corpus is a test of its own.
    tests = [[p.relative_to(ROOT).as_posix(), "."] for p in sorted(ROOT.glob("examples/*/check.py"))]
    tests += [["tests/example_scenarios.py", "."]]
    corpus = sorted(layout.at(ROOT).runtime.glob("run-*"))
    tests += [["-m", "cardlang.harness.scenario", ".", f"runtime/{d.name}"] for d in corpus]
    failures = 0
    log = Path(tempfile.mkdtemp()) / "stack.txt"
    env = dict(os.environ, CARDLANG_TFM_STACK_LOG=str(log))
    start = time.monotonic()
    with ThreadPoolExecutor(args.jobs) as pool:
        for test, (ok, lines, seconds) in zip(tests, pool.map(lambda t: run(t, env), tests)):
            name = test[-1] if test[0] == "-m" else test[0]
            print(f"[{'ok    ' if ok else 'FAILED'}] {name}: {len(lines)} lines, {seconds:.0f} s", flush=True)
            if not ok:
                print("\n".join("    " + line for line in lines[-30:]), flush=True)
            failures += not ok
    print(f"{len(tests)} tests in {time.monotonic() - start:.0f} s, {args.jobs} at a time")
    failures += not corpus
    stacks = [tuple(map(int, line.split())) for line in log.read_text().splitlines()] if log.exists() else []
    if stacks:
        print(f"the partition's stack: at most {max(u for _, u in stacks)} of {stacks[0][0]} bytes, over {len(stacks)} runs")
    print("ALL PASS" if not failures else f"{failures} FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
