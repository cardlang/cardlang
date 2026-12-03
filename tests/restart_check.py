"""Checks that an installed application survives a restart (vm/execution-model.md VEX-43), run by tests/run_checks.py.

1. The storage fingerprint (vm/image-format.md IMG-14) stays the same when a program changes its code, its constants,
   its session globals, its comments or its folder, and differs when the stored data's shape changes.
2. On the Python VM and the C VM: after a restart an application is still installed, with no session. Its persistent
   data and keys are there, its session data and volatile keys aren't, and on_install didn't run again. An application
   that wasn't installed still isn't, and one that is can't be resumed again.
Usage: uv run python -I tests/restart_check.py . [--backend pyvm|cvm|cvmj]
"""
import argparse, hashlib, pathlib, sys, tempfile
from cardlang.bytecode import disasm
from cardlang.compiler import compiler
from cardlang.harness import backends

# The persistent globals are first, so that each variant below changes one thing.
PROGRAM = """
enum Mode { Idle; Active; }
struct Entry { id: u16; mode: Mode; }
const STEP: u32 = 1;
const ENTRIES: u32 = 3;
persistent total: u32;
persistent other: u32;
persistent entries: Entry[ENTRIES];
persistent flag: bool;
session count: u32;

function on_install() {
    total = 7;
    return Ok();
}

command process(request: ref u8[], response: inout u8[]) -> u32 {
    total = total + STEP;
    count = count + 1;
    response[0] = truncate<u8>(total);
    response[1] = truncate<u8>(count);
    return Ok(2);
}
"""

SAME = {
    "code": ("response[1] = truncate<u8>(count);", "response[1] = truncate<u8>(count + 0);"),
    "a constant": ("STEP: u32 = 1", "STEP: u32 = 2"),
    "a session global added": ("session count: u32;", "session count: u32;\nsession extra: u8[4];"),
    "a session global between persistent ones": ("persistent other: u32;", "session extra: u8;\npersistent other: u32;"),
    "a comment": ("persistent flag: bool;", "// whether it's set\npersistent flag: bool;"),
    "an array length written another way": ("Entry[ENTRIES]", "Entry[3]"),
}
DIFFERENT = {
    "a global added": ("persistent flag: bool;", "persistent flag: bool;\npersistent extra: u8;"),
    "a global removed": ("persistent flag: bool;\n", ""),
    "a global renamed": ("persistent flag: bool;", "persistent flag2: bool;"),
    "two globals of one type swapped": ("persistent other: u32;\n", "", "persistent total: u32;", "persistent other: u32;\npersistent total: u32;"),
    "a global retyped, with the same size": ("persistent other: u32;", "persistent other: i32;"),
    "an array's length": ("ENTRIES: u32 = 3", "ENTRIES: u32 = 4"),
    "a struct's field added": ("mode: Mode; }", "mode: Mode; spare: u8; }"),
    "a struct's field renamed": ("id: u16;", "key: u16;"),
    "a struct's field retyped": ("id: u16;", "id: i16;"),
    "a struct's fields reordered": ("id: u16; mode: Mode;", "mode: Mode; id: u16;"),
    "an enum's member added": ("Idle; Active;", "Idle; Active; Locked;"),
    "an enum's member renamed": ("Idle; Active;", "Idle; Busy;"),
    "an enum's members reordered": ("Idle; Active;", "Active; Idle;"),
}

KEYS = """
persistent installs: u8;

function on_install() {
    installs = installs + 1;
    return Ok();
}

command process(request: ref u8[], response: inout u8[]) -> u32 {
    var id: u32 = convert<u32>(request[1]);
    if request[0] == 1 {
        attempt card.key.generate(id, KeySpec { type: KeyType.EcP256Private, storage: KeyStorage.Persistent });
    } else if request[0] == 2 {
        attempt card.key.generate(id, KeySpec { type: KeyType.EcP256Private, storage: KeyStorage.Volatile });
    } else if request[0] == 3 {
        var length: u32 = attempt card.key.export_public(id, inout response);
        return Ok(length);
    }
    response[0] = installs;
    return Ok(1);
}
"""

def main():
    ap = argparse.ArgumentParser(); ap.add_argument("repo"); ap.add_argument("--backend")
    args = ap.parse_args(); ok = True
    def check(name, passed, detail=""):
        nonlocal ok
        ok &= bool(passed); print("PASS" if passed else "FAIL", name, "" if passed else f"| {detail}")

    tmp = pathlib.Path(tempfile.mkdtemp())
    def write(text, folder):
        d = tmp / folder; d.mkdir(exist_ok=True); f = d / "program.card"; f.write_text(text, encoding="utf-8", newline="\n"); return f
    def build(text, folder="a", **kw): return compiler.compile_files([write(text, folder)], **kw)
    def fingerprint(c): return disasm.read_image(c.image)[0]["storage_fingerprint"]

    if args.backend is None:
        base = build(PROGRAM); want = fingerprint(base)
        text = ("0 total:u32\n4 other:u32\n8 entries:[3]struct{id:u16,mode:enum{Idle,Active}}\n17 flag:bool\n")
        check("the description is IMG-14's", base.storage_description() == text, base.storage_description())
        check("the fingerprint is its SHA-256", want == hashlib.sha256(text.encode()).digest())
        check("the same from another folder", fingerprint(build(PROGRAM, "b")) == want)
        check("the same without debug information", fingerprint(build(PROGRAM, debug=False)) == want)
        for table, same in ((SAME, True), (DIFFERENT, False)):
            for name, subst in table.items():
                text = PROGRAM
                for old, new in zip(subst[::2], subst[1::2]):
                    assert text.count(old) >= 1, (name, old)
                    text = text.replace(old, new)
                c = build(text)
                check(f"{'the same' if same else 'another'} after a change: {name}", (fingerprint(c) == want) == same)

    backend = args.backend or "pyvm"
    card = backends.build(backend, [write(PROGRAM, "run")])
    def refused(fn):
        try: fn()
        except (RuntimeError, AssertionError): return True
        return False
    card.restart()
    check(f"{backend}: not installed before, not installed after", refused(card.session_start))
    out = [card.install(), card.session_start(), card.command([], 8), card.command([], 8)]
    check(f"{backend}: the application runs", out[2:] == [("ok", [8, 1]), ("ok", [9, 2])], out)
    card.restart()
    check(f"{backend}: no session after a restart", refused(lambda: card.command([], 8)))
    out = [card.session_start(), card.command([], 8)]
    check(f"{backend}: persistent data stays, session data goes, on_install doesn't run", out[1] == ("ok", [10, 1]), out)
    check(f"{backend}: an installed application can't be resumed", refused(card.resume))
    card.interrupt_next_commit()
    out = card.command([], 8); card.restart(); card.session_start(); after = card.command([], 8)
    check(f"{backend}: an interrupted update is undone", out == ("none",) and after == ("ok", [11, 1]), (out, after))

    card = backends.build(backend, [write(KEYS, "keys")])
    card.install(); card.session_start()
    made = [card.command([1, 1], 8), card.command([2, 2], 8)]
    before = [card.command([3, i], 65) for i in (1, 2)]
    card.restart(); card.session_start()
    after = [card.command([3, i], 65) for i in (1, 2)]
    check(f"{backend}: a persistent key stays, a volatile one goes",
          made == [("ok", [1])] * 2 and all(r[0] == "ok" for r in before) and after[0] == before[0] and after[1][0] == "err",
          (made, before, after))
    check(f"{backend}: on_install ran once", card.command([0, 0], 8) == ("ok", [1]))
    print("ALL PASS" if ok else "FAILURES")
    return ok

if __name__ == "__main__":
    sys.exit(0 if main() else 1)
