"""The guide's playground (guide/docs/playground.md): a program and a scenario, as text, checked, compiled and run.

The page runs this module in the reader's browser, in Pyodide, on the toolchain bundle of editors/vscode/bundle.py.
`run` answers what `clc check`, `clc build`, `clc disasm` and `clc run` would print for the same files, as one
JSON-able dict. It writes the two texts as files in a directory of its own, so the diagnostics and the steps name
them as `clc` would: program.card and program.scenario.

    from cardlang import playground
    playground.run(program_text, scenario_text)       # {"diagnostics": [...], "figures": {...}, ...}

The program is built for the binding its first lines name (`// binding: iso7816`), or for none, as `clc` does, and runs
on the Python VM, the path a device takes: compile, then run the image.
"""
import pathlib, tempfile
from cardlang.front import diagnose
from cardlang.front.lexcheck import header

PROGRAM = "program.card"
SCENARIO = "program.scenario"
BACKEND = "pyvm"

def run(program, scenario="", workdir=None):
    """Check, compile and run `program` (text), then `scenario` (text, or empty for none). The answer:
    - diagnostics: [{code, message, file, line, column}], empty for a valid program; nothing else is filled then;
    - figures: the device's image (no debug information), as `clc build --no-debug` reports it, and the size of the
      debug information that the listing's image has besides;
    - disassembly: `clc disasm`'s listing, with the source lines;
    - steps: `clc run`'s lines, and result: its last line, or None without a scenario."""
    out = {"diagnostics": [], "figures": None, "disassembly": None, "steps": [], "result": None}
    d = pathlib.Path(workdir or tempfile.mkdtemp(prefix="playground-"))
    source = d / PROGRAM
    source.write_text(program, encoding="utf-8")
    binding = header(program.encode("utf-8")).get("binding")
    out["diagnostics"] = [dict(x, file=pathlib.Path(x["file"]).name if x["file"] else None)
                          for x in diagnose.check([source], binding, "application")]
    if out["diagnostics"]:
        return out
    from cardlang.compiler import compiler
    from cardlang.bytecode import disasm
    c = compiler.compile_files([source], binding)
    r = c.report
    out["figures"] = {"image": r["image"] - r["debug"], "code": r["code"], "constants": r["const"],
                      "functions": len(r["functions"]), "stack": r["stack_need"], "persistent": r["persistent"],
                      "session": r["session"], "natives": len(r["natives"]), "debug": r["debug"],
                      "binding": binding}
    out["disassembly"] = disasm.listing(c.image)
    if scenario.strip():
        from cardlang.harness import backends, scenario as runner
        card = backends.build(BACKEND, [source], binding)
        trace = lambda *step: out["steps"].append(runner.trace_line(SCENARIO, card, *step))
        try:
            problem = runner.run_scenario(card, scenario, trace)
        except (ValueError, IndexError) as e:            # a step the runner can't read, such as `command 0g`
            problem = f"a step that can't be read, after {len(out['steps'])} steps ran: {e}"
        out["result"] = f"{SCENARIO}: " + ("passed" if problem is None else "FAILED, " + problem) + f" ({BACKEND})"
    return out
