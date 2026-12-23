"""Run the repository's checks: every reference checker over the conformance tests it covers, and every check of the tools.

Usage (from the repository root):
    uv run python -I tests/run_checks.py                  the full run, before a commit
    uv run python -I tests/run_checks.py --quick          a quick run, after an edit
    uv run python -I tests/run_checks.py journal cvmj     the rows that have any of these words in their command
    uv run python -I tests/run_checks.py --list           the rows, without running them

--jobs N runs N rows at a time; the default is the number of processors, and at most 8.

The runs on the C VM need it built first (ports/host/README.md):
    cmake -S ports/host -B ports/host/build
    cmake --build ports/host/build
Without it, they are skipped and counted as skipped, not passed; --require-cvm (as in CI) makes them required.

Exit status 0 means every test of the rows that ran produced its expected result.
"""
import argparse, os, pathlib, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from cardlang import layout

ROOT = pathlib.Path(__file__).resolve().parent.parent

# (checker, test glob or None for the checker's default, what it verifies). A checker is a module of the package, run
# with -m (a front-end module runs its chapter's conformance tests), or a script's path from the repository root.
# A row marked QUICK is in the quick run too: together they take about ten seconds, and cover the language, the compiler and the VMs.
QUICK = "quick"
RUNS = [
    ("cardlang.front.lexcheck", None, "lexical results of every test, and every design-note code block", QUICK),
    ("cardlang.front.namcheck", None, "chapter 3 name rules on nam-* tests", QUICK),
    ("cardlang.front.typecheck", None, "chapter 4 type rules on typ-* tests", QUICK),
    ("cardlang.front.consteval", None, "chapter 5 constant evaluation on cex-* tests", QUICK),
    ("cardlang.front.expcheck", None, "chapter 6 expression typing on exp-* tests", QUICK),
    ("cardlang.front.stmcheck", None, "chapter 7 statements on stm-* tests", QUICK),
    ("cardlang.front.funcheck", None, "chapter 8 functions and references on fun-* tests", QUICK),
    ("cardlang.front.outcheck", None, "chapter 9 outcomes and errors on out-* tests", QUICK),
    ("cardlang.front.stacheck", None, "chapter 10 state on sta-* tests", QUICK),
    ("cardlang.front.txncheck", None, "chapter 11 transactions on txn-* tests", QUICK),
    ("cardlang.front.hepcheck", None, "chapter 12 host entry point on hep-* tests", QUICK),
    ("cardlang.front.pltcheck", None, "Annex B catalog-dependent rules on plt-* tests", QUICK),
    # The full checker chain (pltcheck builds on all the others, adds the HEP-16 scaffold to
    # fragments and loads the test-only platform catalog) must accept every valid test and give the expected error for the
    # invalid tests of chapters 6 to 11.
    ("cardlang.front.pltcheck", "valid/*", "full checker on every valid test", QUICK),
    ("cardlang.front.pltcheck", "invalid/exp-*", "full checker on chapter 6 invalid tests", QUICK),
    ("cardlang.front.pltcheck", "invalid/stm-*", "full checker on chapter 7 invalid tests", QUICK),
    ("cardlang.front.pltcheck", "invalid/fun-*", "full checker on chapter 8 invalid tests", QUICK),
    ("cardlang.front.pltcheck", "invalid/out-*", "full checker on chapter 9 invalid tests", QUICK),
    ("cardlang.front.pltcheck", "invalid/sta-*", "full checker on chapter 10 invalid tests", QUICK),
    ("cardlang.front.pltcheck", "invalid/txn-*", "full checker on chapter 11 invalid tests", QUICK),
    # Diagnostics with source positions: the front end the language server and `clc` use.
    ("tests/poscheck.py", None, "diagnostics: valid programs clean; every error with its code at a position", QUICK),
    ("tests/clc_check.py", None, "clc: check, build, disasm and run on the applets and scenarios"),
    ("tests/debug_check.py", None, "debug information: lines, variables, globals, traps; never changes the code", QUICK),
    ("tests/restart_check.py", None, "storage fingerprint: changes with the stored data's shape only; resuming, on pyvm", QUICK),
    ("tests/lsp_check.py", None, "language server: a scripted editor session, diagnostics as you type"),
    ("tests/semantic_check.py", None, "semantic colouring: every identifier has a kind; a pinned sample", QUICK),
    ("tests/dap_check.py", None, "debug adapter: breakpoints, stepping, stack, variables, traps"),
    ("tests/c_style.py", None, "the C code against vm/c-style.md: layout, names, length, nesting, comments", QUICK),
    ("tests/card_style.py", None, "the applets against language/style.md: layout, names, numbers, length, comments", QUICK),
    ("editors/vscode/check_extension.py", None, "VS Code extension: grammars, keywords and steps match the language", QUICK),
    ("tests/guidecheck.py", None, "the guide: every example compiles, fails as it says, or passes its scenario"),
    ("tests/playground_check.py", None, "the guide's playground: clc's diagnostics, figures, listing and steps, from text"),
    ("tests/guide_reference.py", "--check", "the guide's platform reference matches the catalog, the types, CardError and RTF-4", QUICK),
    # References stay correct: links, anchors and named files in every document; paths only through layout.
    ("tests/linkcheck.py", None, "links, anchors and named files in every document; repository paths only through layout", QUICK),
    # Consistency of the specification text itself.
    ("tests/speccheck.py", None, "rules and marks, references, CE classes, traps, tables, fragments, B.12, D.2, D.3, index, test marks", QUICK),
    # The CardLang Base Profile (platform/).
    ("tests/profilecheck.py", None, "Base Profile rules, CardError table, types and catalog", QUICK),
    ("tests/crypto_check.py", None, "test crypto: AES-GCM and AES-CBC against cryptography, on random inputs"),
    *(("tests/journal_check.py", f"--part {i}/4 --seeds 1 --ops 14",                     # slow, so shared among four rows
       "storage journal model: a power cut at every flash operation, failed read-backs, failing closed") for i in range(1, 5)),
    # Annex A, checked mechanically: an Earley recognizer built from the EBNF in the annex.
    ("cardlang.front.grammar", None, "Annex A derives every test except CE-SYN-1 ones", QUICK),
    ("cardlang.front.grammar", "--notes", "Annex A derives every checker-accepted design-note block", QUICK),
    # The reference interpreter compiles each runtime test with pltcheck, then runs its scenario.
    ("cardlang.interp.interp", None, "runtime scenarios in language/conformance/runtime/", QUICK),
    # The compiler: its static typer types every expression of every program it must compile.
    ("cardlang.compiler.typer", None, "compiler typer: every valid, runtime and example program fully typed", QUICK),
    ("tests/compile_all.py", None, "compiler: every valid, runtime and example program compiles (V-12 item 3)", QUICK),
    # The compiler and the Python VM as a backend of the harness: the same scenarios (V-12).
    ("cardlang.harness.scenario", "--backend pyvm", "pyvm: runtime scenarios on the Python VM (V-12 item 1)", QUICK),
    ("tests/check_state.py", None, "pyvm: all VM state in its context, within 1 KiB (V-31, V-2)"),
    ("tests/card_check.py", None, "virtual card on pyvm: APDUs, the ISO 7816 transport, the examples behind it"),
    ("tests/fido2_client_check.py", None, "virtual card on pyvm: python-fido2's client and server against the FIDO2 applet"),
    # The C VM, as built by CMake with any C11 toolchain, through cffi: the same scenarios.
    ("tests/compile_all.py", "--backend cvm", "cvm: every compiled image loads in the C VM (V-12 item 3)", QUICK),
    ("cardlang.harness.scenario", "--backend cvm", "cvm: runtime scenarios on the C VM", QUICK),
    *(("tests/journal_check.py", f"--part {i}/2 --seeds 1 --ops 14 --journal c",
       "C storage journal: the same power cuts and failures as the model") for i in (1, 2)),
    ("cardlang.harness.scenario", "--backend cvmj", "cvmj: runtime scenarios on the C VM, its storage in the journal on flash", QUICK),
    ("tests/cbor_check.py", "--backend cvm", "cvm: CBOR on random input, against the reference", QUICK),
    ("tests/interpreter_check.py", "--backend cvm", "cvm: the interpreter on generated programs, against the Python VM", QUICK),
    ("tests/natives_check.py", "--backend cvm", "cvm: the native library on random calls, against the Python VM"),
    ("tests/natives_check.py", "--backend cvmj", "cvmj: the same, the HAL's storage and keys in the journal"),
    ("tests/restart_check.py", "--backend cvm", "cvm: an installed application resumes after a restart", QUICK),
    ("tests/restart_check.py", "--backend cvmj", "cvmj: the same, its storage recovered from the journal", QUICK),
    ("tests/card_check.py", "--backend cvm", "virtual card on cvm: the transport and the examples behind it"),
    ("tests/fido2_client_check.py", "--backend cvm", "virtual card on cvm: python-fido2's client and server against the FIDO2 applet"),
]

# The example applets: each examples/<app>/check.py checks its applet independently of the applet's own logic,
# and every example scenario must pass, on every backend (V-12 item 2). They are found, not listed, so a new applet is
# checked as soon as its folder exists.
BACKENDS = ("interp", "pyvm", "cvm", "cvmj")

# The example rows of the quick run: every applet on the C VM, and the smallest on the Python VM too.
QUICK_EXAMPLES = {("device-vault", "pyvm"), ("*", "cvm")}

def example_runs():
    L = layout.at(ROOT)
    def mark(app, b): return (QUICK,) if {(app, b), ("*", b)} & QUICK_EXAMPLES else ()
    for check in sorted(L.examples.glob("*/check.py")):
        app = check.parent.name
        for b in BACKENDS:
            yield (check, f"--backend {b}", f"examples/{app} on {b}: a session, checked independently", *mark(app, b))
    for b in BACKENDS:
        yield (L.tests / "example_scenarios.py", f"--backend {b}", f"every example scenario on {b}", *mark(None, b))

# The rows that take the longest, in the order they start, so that none of them is left to run alone at the end.
SLOW = ("card_check", "journal_check", "fido2", "c_style", "natives_check")

def label(script):
    """How a run's script is shown: a checker by its name, an applet's checker by its applet."""
    if isinstance(script, str) and not script.endswith(".py"): return script.rsplit(".", 1)[-1]
    s = pathlib.Path(script)
    if s.name == "check.py": return f"{s.parent.name}/check.py"
    return s.name

def cvm_built():
    from cardlang.harness import cvm_backend
    return cvm_backend.library_path() is not None

def command(row):
    """A row's checker and arguments, as --list shows them and as names on the command line match them."""
    script, args = row[0], row[1]
    if not isinstance(script, str): script = script.relative_to(ROOT).as_posix()
    return f"{script} {args}" if args else script

def needs_cvm(args):
    return args[-2:] in (["--backend", "cvm"], ["--backend", "cvmj"], ["--journal", "c"])

def run(row):
    """Run one row: its exit status, output, errors, and seconds."""
    script, args = row[0], (row[1] or "").split()
    target = ["-m", script] if isinstance(script, str) and not script.endswith(".py") else [str(ROOT / script)]
    start = time.monotonic()
    r = subprocess.run([sys.executable, "-I", *target, str(ROOT)] + args, stdin=subprocess.DEVNULL, capture_output=True,
                       text=True, encoding="utf-8", errors="replace")
    return r.returncode, r.stdout, r.stderr, time.monotonic() - start

def main():
    ap = argparse.ArgumentParser(description="Run the repository's checks.")
    ap.add_argument("names", nargs="*", help="run only the rows that have any of these words in their command")
    ap.add_argument("--quick", action="store_true", help="the quick run: not enough for a commit")
    ap.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1), help="rows at a time (default: %(default)s)")
    ap.add_argument("--require-cvm", action="store_true", help="fail, instead of skipping, if the C VM isn't built")
    ap.add_argument("--list", action="store_true", help="show the rows, without running them")
    args = ap.parse_args()
    if args.jobs < 1: ap.error("--jobs takes at least 1")
    sys.stdout.reconfigure(errors="replace")

    every = RUNS + list(example_runs())
    rows = [r for r in every if (not args.quick or QUICK in r[3:]) and (not args.names or any(n in command(r) for n in args.names))]
    if not rows: ap.error("no row matches; --list shows them all")
    if args.list:
        for r in rows: print(f"{'quick' if QUICK in r[3:] else 'full ':5}  {command(r)}")
        return 0

    start = time.monotonic(); failures = skipped = 0
    have_cvm = cvm_built()
    pool = ThreadPoolExecutor(args.jobs)
    todo = [i for i, r in enumerate(rows) if have_cvm or not needs_cvm((r[1] or "").split())]
    todo.sort(key=lambda i: next((k for k, s in enumerate(SLOW) if s in command(rows[i])), len(SLOW)))
    results = {i: pool.submit(run, rows[i]) for i in todo}
    try:
        for i, row in enumerate(rows):                                              # printed in the table's order
            name, arguments, what = label(row[0]), row[1] or "(default)", row[2]
            if i not in results:
                if args.require_cvm:
                    print(f"[FAILED] {name:13} {arguments:18}    0 passed         - {what}")
                    print("         the C VM is not built, and --require-cvm requires it", flush=True); failures += 1
                else:
                    print(f"[skip  ] {name:13} {arguments:18}    -                 - {what}", flush=True); skipped += 1
                continue
            code, out, err, seconds = results[i].result()
            lines = out.splitlines()
            passed = sum(1 for l in lines if l.startswith("PASS"))
            failed = [l for l in lines if l.startswith("FAIL") and l != "FAILURES"]     # FAILURES: a checker's last line
            bad = bool(failed) or code != 0 or "FAILURES" in lines
            print(f"[{'FAILED' if bad else 'ok':6}] {name:13} {arguments:18} {passed:4} passed {seconds:5.1f} s - {what}")
            for l in failed:
                print("         " + l)
            if bad and not failed:                                  # it stopped before it could name a failed test
                print(f"         the checker ended with status {code}:\n" + (err or "\n".join(lines[-10:])))
            elif bad and err:
                print(err)
            sys.stdout.flush()
            if bad: failures += max(len(failed), 1)
    finally:
        pool.shutdown(cancel_futures=True)
    if skipped:
        from cardlang.harness import cvm_backend
        print(f"{skipped} run(s) on the C VM skipped: it is not built. Build it with {cvm_backend.BUILD_HINT}.")
    which = "ALL" if len(rows) == len(every) else "QUICK" if args.quick and not args.names else "SELECTED"
    print(f"{len(rows)} of {len(every)} rows in {time.monotonic() - start:.0f} s, {args.jobs} at a time")
    print((f"{which} CHECKS PASSED" + (f" ({skipped} skipped)" if skipped else "")) if failures == 0 else f"{failures} FAILURE(S)")
    return 0 if failures == 0 else 1

if __name__ == "__main__":
    sys.exit(main())
