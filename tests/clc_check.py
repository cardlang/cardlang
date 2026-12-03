"""Checks of clc, cardlang.cli, run by tests/run_checks.py.

Each check runs clc as a subprocess, as the extension will, and looks at its exit status and output.
Usage: uv run python -I tests/clc_check.py .
"""
import sys, subprocess, pathlib, tempfile, json, shutil
from cardlang import layout

def clc(repo, *args):
    r = subprocess.run([sys.executable, "-I", "-m", "cardlang.cli", *args], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", cwd=repo)
    return r.returncode, r.stdout + r.stderr

def main(repo):
    ok = True
    def check(name, passed, detail=""):
        nonlocal ok
        ok &= passed; print("PASS" if passed else "FAIL", name, "|", detail.strip().splitlines()[-1] if detail.strip() else "")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        for app in ("fido2", "piv"):
            rc, out = clc(repo, "check", f"examples/{app}"); check(f"check examples/{app}", rc == 0 and "ok" in out, out)
            rc, out = clc(repo, "build", f"examples/{app}", "-o", str(tmp / f"{app}.clvm"), "--json")
            info = json.loads(out) if rc == 0 else {}
            check(f"build examples/{app}", rc == 0 and (tmp / f"{app}.clvm").stat().st_size == info.get("image"), out)
            rc, out = clc(repo, "disasm", str(tmp / f"{app}.clvm")); check(f"disasm {app}.clvm", rc == 0 and "function 0" in out, out)
            rc, out = clc(repo, "build", f"examples/{app}", "-o", str(tmp / f"{app}-plain.clvm"), "--no-debug", "--json")
            plain = (tmp / f"{app}-plain.clvm").read_bytes() if rc == 0 else b""
            check(f"build --no-debug examples/{app}", rc == 0 and 0 < len(plain) == info.get("image", 0) - info.get("debug", 0)
                  and b".card" not in plain, f"{info.get('image')} bytes, {len(plain)} without debug information")
            rc, out = clc(repo, "disasm", str(tmp / f"{app}-plain.clvm"))
            check(f"disasm {app}.clvm without debug information", rc == 0 and "function 0" in out, out)
        bad = str(layout.at(repo).invalid / "exp-105-mixed-arithmetic.card")
        rc, out = clc(repo, "check", bad, "--fragment", "--json")
        d = json.loads(out)[0] if rc == 1 else {}
        check("check reports an error with its position", rc == 1 and d.get("code") == "CE-EXP-4" and d.get("line") == 7, out)
        cex = str(layout.at(repo).invalid / "cex-105-overflow.card")    # the code generator alone would accept it
        rc, out = clc(repo, "build", cex, "--fragment", "-o", str(tmp / "cex.clvm"))
        check("build refuses an invalid program", rc == 1 and "CE-CEX-3" in out and not (tmp / "cex.clvm").exists(), out)
        probe = ("import sys, pathlib; from cardlang.compiler import compiler\n"
                 "try: compiler.compile_files([pathlib.Path(sys.argv[1])], None, True)\n"
                 "except compiler.InvalidProgram as e: print('refused', e.diagnostics[0]['code'])\n")
        r = subprocess.run([sys.executable, "-I", "-c", probe, cex], capture_output=True, text=True, encoding="utf-8")
        check("compile_files refuses an invalid program itself", r.stdout.strip() == "refused CE-CEX-3", r.stdout + r.stderr)
        sc = layout.at(repo).runtime / "run-020-crypto" / "scenario.txt"
        from cardlang.harness import cvm_backend
        backends_here = ("interp", "pyvm", "cvm") if cvm_backend.library_path() else ("interp", "pyvm")
        if "cvm" not in backends_here: print("SKIP run run-020 on cvm | the C VM is not built")
        for backend in backends_here:
            rc, out = clc(repo, "run", str(sc), "--backend", backend); check(f"run run-020 on {backend}", rc == 0 and "passed" in out, out)
        wrong = tmp / "wrong"; shutil.copytree(sc.parent, wrong)
        text = (wrong / "scenario.txt").read_text(encoding="utf-8").replace("expect ok ba 78 16 bf", "expect ok ba 78 16 be", 1)
        (wrong / "scenario.txt").write_text(text, encoding="utf-8")
        rc, out = clc(repo, "run", str(wrong / "scenario.txt"))
        check("run reports a failed expectation", rc == 1 and "FAIL expect" in out and "FAILED" in out, out)
    print("ALL PASS" if ok else "FAILURES")
    return ok

if __name__ == "__main__":
    sys.exit(0 if main(pathlib.Path(sys.argv[1]).resolve()) else 1)
