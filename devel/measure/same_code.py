"""Whether a change of the C code leaves the machine code as it was.

    CARDLANG_CROSS_CC=<clang> uv run python -I devel/measure/same_code.py [REF]
    uv run python -I devel/measure/same_code.py --objects BEFORE AFTER --objdump <objdump>

The first form compiles every C file of the VM, the journal and the PC port as it is in the commit REF (default: HEAD) and as it is in the working tree,
and compares the two. REF must have the ports/ folder. The VM and the journal are compiled for Cortex-M4 and Cortex-M0+, as devel/measure/cvm_measure.py
does, and the host HAL and the tests for the compiler's own target. CARDLANG_CROSS_CC is as for cvm_measure.

The second form compares two object files, or two folders of them, that were built some other way: those of TF-M's build.

Names don't count, since they aren't in the machine code: every symbol is replaced by its place in the order in which the
symbols first appear. Renames are listed, for a reader to check that each is meant: two functions whose names were swapped
would look like two renames. Everything else must be the same: instructions, constants, and initialised data.

Exit status 0 means the code is the same.
"""
import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

from cardlang import layout
from cardlang.harness import cvm_backend

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cvm_measure                                                                                         # noqa: E402

REPO = layout.at().root
PARTS = ("vm/c", "ports/journal", "ports/host")
ON_DEVICE = ("vm/c/src/", "ports/journal/")          # whose code runs on a device; the rest is for the host
HOST = {"host": []}
SYMBOL = re.compile(r"<([^>+-]+)([+-]0x[0-9a-f]+)?>")
SECTION = re.compile(r"(section \.(?:text|rodata|data|bss)\.)([\w.$]+)")
RELOCATION = re.compile(r"(\b(?:R|IMAGE_REL)_\w+\s+)([^\s+-]+)")


def canonical(objdump, obj):
    """The object's code and data as text, with its symbols numbered, and the symbols in that order."""
    code = subprocess.run([objdump, "-d", "-r", "--no-show-raw-insn", str(obj)], capture_output=True, text=True, check=True)
    data = subprocess.run([objdump, "-s", str(obj)], capture_output=True, text=True, check=True).stdout
    names = {}

    def number(name):
        return f"S{names.setdefault(name, len(names))}"

    lines = []
    for line in code.stdout.splitlines()[3:]:
        line = SECTION.sub(lambda m: m[1] + number(m[2]), line)       # with a section for each function, it's named
        line = SYMBOL.sub(lambda m: f"<{number(m[1])}{m[2] or ''}>", line)
        line = RELOCATION.sub(lambda m: m[1] + number(m[2]), line)
        lines.append(" ".join(line.split()))        # objdump's columns depend on the length of the names
    keep = False
    for line in data.splitlines():
        if line.startswith("Contents of section"):
            keep = re.search(r"section \.(rodata|rdata|data)", line) is not None
        if keep:
            lines.append(SECTION.sub(lambda m: m[1] + number(m[2]), line))
    return lines, list(names)


def compare(name, before, after, objdump):
    a, names_a = canonical(objdump, before)
    b, names_b = canonical(objdump, after)
    if a != b:
        at = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
        print(f"DIFFERENT {name}: from line {at} of {len(a)} and {len(b)}")
        for side, lines in (("before", a), ("after", b)):
            print(f"    {side:6} {lines[at].strip() if at < len(lines) else '(the end)'}")
        return False
    renamed = [f"{x} -> {y}" for x, y in zip(names_a, names_b) if x != y]
    print(f"same      {name}: {len(a)} lines" + (f"; renamed: {', '.join(renamed)}" if renamed else ""))
    return True


def flags(root, name):
    L = layout.at(root)
    include = [L.vm_c / "include", L.vm_c / "src", L.vm_c / "test", L.journal, L.host / "hal"]
    common = ["-std=c11", "-Os", "-fno-common", "-w", *(f"-I{d}" for d in include)]
    if name.startswith(ON_DEVICE):
        return common + ["-ffreestanding"]
    mbedtls = cvm_backend.build_tree() / "_deps" / "mbedtls-src" / "include"
    return common + ["-DCL_HAL_OP_CTX_SIZE=416u", "-isystem", str(mbedtls)]


def build(compiler, root, out):
    """Every C file of the tree at root, compiled for its targets: {(file, target): object}."""
    shim = out / "shim"
    shim.mkdir(parents=True)
    (shim / "string.h").write_text(cvm_measure.SHIM, encoding="utf-8")
    objects = {}
    for source in sorted(p for part in PARTS for p in (root / part).rglob("*.c")):
        path = source.relative_to(root)
        if any(part.startswith("build") for part in path.parts):
            continue
        name = path.as_posix()
        for target, options in (cvm_measure.TARGETS if name.startswith(ON_DEVICE) else HOST).items():
            obj = out / f"{target}-{name.replace('/', '-')}.o"
            shim_flag = [f"-I{shim}"] if target != "host" else []
            r = subprocess.run([str(compiler), *options, *shim_flag, *flags(root, name), "-c", str(source), "-o", str(obj)])
            if r.returncode != 0:
                sys.exit(f"same_code: {source} doesn't compile for {target}")
            objects[name, target] = obj
    return objects


def compare_trees(ref):
    named = os.environ.get("CARDLANG_CROSS_CC") or sys.exit("same_code: set CARDLANG_CROSS_CC, as for cvm_measure.py")
    compiler = pathlib.Path(shutil.which(named) or named)
    objdump = cvm_measure.tool(compiler.parent, "llvm-objdump")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        archive = tmp / "before.tar"
        subprocess.run(["git", "-C", str(REPO), "archive", "-o", str(archive), ref, *PARTS], check=True)
        with tarfile.open(archive) as tar:
            tar.extractall(tmp / "before", filter="data")
        before = build(compiler, tmp / "before", tmp / "objects-before")
        after = build(compiler, REPO, tmp / "objects-after")
        ok = True
        for key in sorted(set(before) | set(after)):
            name = f"{key[0]} ({key[1]})"
            if key not in before or key not in after:
                print(f"DIFFERENT {name}: it's only there {'after' if key in after else 'before'} the change")
                ok = False
            else:
                ok &= compare(name, before[key], after[key], objdump)
        return ok


def compare_objects(before, after, objdump):
    if before.is_file():
        return compare(before.name, before, after, objdump)
    names = {side: {p.relative_to(side).as_posix() for p in side.rglob("*") if p.suffix in (".o", ".obj")}
             for side in (before, after)}
    ok = names[before] == names[after] and bool(names[before])
    if not ok:
        print("DIFFERENT: the folders hold other object files, or none:", sorted(names[before] ^ names[after]))
    for name in sorted(names[before] & names[after]):
        ok &= compare(name, before / name, after / name, objdump)
    return ok


def main():
    ap = argparse.ArgumentParser(description="Compare the machine code of two versions of the C code.")
    ap.add_argument("ref", nargs="?", default="HEAD", help="the commit to compare the working tree with")
    ap.add_argument("--objects", nargs=2, type=pathlib.Path, metavar=("BEFORE", "AFTER"), help="compare these instead")
    ap.add_argument("--objdump", default="objdump", help="the objdump for --objects")
    args = ap.parse_args()
    ok = compare_objects(*args.objects, args.objdump) if args.objects else compare_trees(args.ref)
    print("THE SAME CODE" if ok else "THE CODE DIFFERS")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
