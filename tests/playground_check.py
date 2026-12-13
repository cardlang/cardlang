"""The playground's Python side (src/cardlang/playground.py), under CPython: it answers what clc does.

The vault of the guide's first chapter, as the playground gets it, gives clc's figures, listing and steps exactly; an
invalid program gives its diagnostics with positions in program.card; a failing expectation, a trap, a malformed step
and a binding named in the first line come out as clc would show them. Every scenario of the guide, which the
site offers to try, passes in the playground.

Usage: uv run python -I tests/playground_check.py .
"""
import sys, io, pathlib, tempfile, contextlib
from cardlang import layout, playground, cli
from cardlang.compiler import compiler
from cardlang.bytecode import disasm

ROOT = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else layout.at().root
L = layout.at(ROOT)
sys.path.insert(0, str(L.root / "tests"))
import guidecheck

results = []
def check(name, cond, detail=""):
    results.append(bool(cond)); print(("PASS " if cond else "FAIL ") + name + ("" if cond else " | " + str(detail)))

def vault():
    """Chapter 1's vault program as it stands at its first scenario, and that scenario."""
    decls = {}
    for _, _, note, text, _ in guidecheck.blocks(L.guide / "docs" / "01-getting-started.md"):
        words = (note or "").split()
        if words[:2] == ["program", "vault"]: decls.update(guidecheck.declarations(text))
        elif words[:2] == ["scenario", "vault"]:
            return "\n\n".join(d.strip("\n") for d in decls.values()) + "\n", text
    raise SystemExit("no vault scenario in chapter 1")

def clc(*args):
    out = io.StringIO()
    with contextlib.redirect_stdout(out): status = cli.main(list(args))
    return status, out.getvalue().splitlines()

TRAPPING = """errors DemoError {
    Empty = 1;
}

// The first byte plus one: 0xFF overflows, which traps.
command process(request: ref u8[], response: inout u8[]) -> u32 {
    require request.length >= 1 else DemoError.Empty;
    var value: u8 = request[0];
    value += 1;
    response[0] = value;
    return Ok(1);
}
"""

def main():
    program, steps = vault()
    d = pathlib.Path(tempfile.mkdtemp(prefix="playground-check-"))
    got = playground.run(program, steps, d)         # the same files as clc's below: the debug information names them
    (d / playground.PROGRAM).write_text(program, encoding="utf-8")
    (d / playground.SCENARIO).write_text(steps, encoding="utf-8")
    device = compiler.compile_files([d / playground.PROGRAM], None, debug=False).report
    status, lines = clc("run", str(d / playground.SCENARIO), "--program", str(d / playground.PROGRAM), "--backend", "pyvm")
    check("the vault: no diagnostics", got["diagnostics"] == [], got["diagnostics"])
    check("the vault: the steps and the result are clc run's lines", status == 0 and got["steps"] + [got["result"]] == lines,
          f"{got['steps']} {got['result']} / {lines}")
    figures = got["figures"] or {}
    want = {"image": device["image"], "code": device["code"], "constants": device["const"], "stack": device["stack_need"],
            "persistent": device["persistent"], "session": device["session"]}
    check("the vault: the figures are the device image's (no debug information)",
          {k: figures.get(k) for k in want} == want, f"{figures} / {want}")
    listing = disasm.listing(compiler.compile_files([d / playground.PROGRAM], None).image)
    check("the vault: the disassembly is clc disasm's, with source lines",
          got["disassembly"] == listing and "program.card:" in listing, got["disassembly"][:200] if got["disassembly"] else None)

    assert "encode_be(counter)" in program
    got = playground.run(program.replace("encode_be(counter)", "encode_be(true)"), steps)
    first = got["diagnostics"][0] if got["diagnostics"] else {}
    check("a type error: a diagnostic at its line in program.card, and nothing run",
          first.get("file") == "program.card" and first.get("line") and first.get("code", "").startswith("CE-")
          and got["figures"] is None and got["steps"] == [], got)
    got = playground.run("command process(request: ref u8[], response: inout u8[]) -> u32 { return Ok(0) }\n$")
    check("a lexical error: a diagnostic with a position", got["diagnostics"] and got["diagnostics"][0]["line"] == 2, got)

    got = playground.run(program, steps.replace("expect ok 00 00 00 00", "expect ok 00 00 00 05"))
    check("a failing expectation: FAIL on its line, and the result says FAILED",
          any("FAIL expect ok 00 00 00 05" in s for s in got["steps"]) and "FAILED" in (got["result"] or ""), got["steps"])
    got = playground.run(TRAPPING, "install\npower_on\ncommand ff\nexpect trap OVERFLOW\n")
    check("a trap: shown with its position in program.card, and expected",
          any("trap OVERFLOW at program.card:9" in s for s in got["steps"]) and "passed" in (got["result"] or ""),
          got["steps"])
    got = playground.run(TRAPPING, "install\npower_on\ncommand 0g\n")
    check("a step that can't be read: a failed result, not an exception",
          "FAILED, a step that can't be read" in (got["result"] or ""), got["result"])
    got = playground.run("// binding: iso7816\n" + TRAPPING.replace("Empty = 1;", "Empty = 0x6700;"))   # a status word (BP-52)
    check("the binding of the first lines, and no scenario: figures, no steps",
          (got["figures"] or {}).get("binding") == "iso7816" and got["steps"] == [] and got["result"] is None, got)
    for md, line, name, program, steps in guidecheck.examples(L.guide / "docs"):
        got = playground.run(program, steps)
        check(f"the guide's example at {md.name}:{line} ({name}) passes in the playground",
              not got["diagnostics"] and "passed" in (got["result"] or ""), got["diagnostics"] or got["steps"][-3:])
    print("ALL PASS" if all(results) else "FAILURES")
    return all(results)

if __name__ == "__main__":
    sys.exit(0 if main() else 1)
