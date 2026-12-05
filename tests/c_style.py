"""The C code follows vm/c-style.md, run by tests/run_checks.py.

1. **Layout:** every C file is as clang-format leaves it, with vm/.clang-format.
2. **Rules:** clang-tidy, with vm/.clang-tidy, less the locals it counts in TRY, and checks of our own for what it can't
   see: macros that leave a function, names and commas in structs, typedefs of pointers, comments, and exceptions
   without a reason.
3. The checks themselves: tests/testdata/c-style/good.c has no finding, and bad.c has those its functions are named after.

A file that doesn't follow the rules yet is in NOT_YET, which excuses it from 2, not from 1. It's checked all the same: a
file that has nothing left to fix must be taken off, so the list only gets shorter. The C tests, under LAYOUT_ONLY, are
excused from 2 for good.

Usage: uv run python -I tests/c_style.py . [--show FILE ...] [--fix-layout FILE ...]

--show prints every finding in the files named, listed or not. --fix-layout lays them out. The host HAL and the C tests
need the headers of Mbed TLS, which the C VM's build fetches (vm/c/README.md); without them they are skipped.
"""
import argparse
import pathlib
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

from cardlang import layout
from cardlang.harness import cvm_backend

# The files that still have to be converted, by their paths from vm/.
NOT_YET = set()

# The C tests only have to be laid out (vm/c-style.md): their numbers are test data, and the rules wouldn't make them
# clearer.
LAYOUT_ONLY = ("c/test/",)

# The rule behind each check of clang-tidy.
TIDY_RULES = {
    "bugprone-assignment-in-if-condition": "CS-10",
    "bugprone-inc-dec-in-conditions": "CS-10",
    "bugprone-macro-parentheses": "CS-22",
    "bugprone-switch-missing-default-case": "CS-31",
    "bugprone-unused-return-value": "CS-29",
    "misc-no-recursion": "CS-32",
    "readability-avoid-nested-conditional-operator": "CS-7",
    "readability-else-after-return": "CS-4",
    "readability-function-cognitive-complexity": "CS-5",
    "readability-function-size": "CS-2, CS-6",
    "readability-identifier-length": "CS-15",
    "readability-identifier-naming": "CS-14",
    "readability-inconsistent-declaration-parameter-name": "CS-14",
    "readability-isolate-declaration": "CS-9",
    "readability-magic-numbers": "CS-19",
    "clang-diagnostic-vla": "CS-32",
}
SHORT_NAMES = {"vm", "id", "pc", "sp", "fp", "iv"}
LEAVING_MACROS = {"TRY", "PUSH", "POP"}
MAX_COLUMNS = 120
MAX_NESTING = 2
TAB = 8

VM = layout.at().vm
SAMPLES = layout.at().tests / "testdata" / "c-style"


# ------------------------------------------------------------------ the files
def c_files():
    """Every C file of ours, by its path from vm/. Build trees are named build*, and hold other projects' code."""
    found = {}
    for path in sorted(VM.rglob("*.[ch]")):
        name = path.relative_to(VM).as_posix()
        if not any(part.startswith("build") for part in name.split("/")):
            found[name] = path
    return found


def mbedtls():
    return cvm_backend.build_tree() / "_deps" / "mbedtls-src" / "include"


def needs_mbedtls(name):
    return name.startswith(("c/hal-host/", "c/test/", "tfm/"))


# The TF-M files that clang-tidy can check here, with stand-ins for the headers that only TF-M has.
TFM_CHECKED = ("tfm/",)


def compile_flags(path=None):
    """The compiler's flags for a file. A TF-M file gets TF-M's headers, and stand-ins for those that only TF-M has. Its
    PSA operations are Mbed TLS's here, which are larger than TF-M's handles, so it gets the host's context size."""
    include = [VM / "c" / d for d in ("include", "src", "journal", "hal-host", "test")]
    flags = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Wvla", "-DCL_HAL_OP_CTX_SIZE=416u"]
    if path is not None and (VM / "tfm") in pathlib.Path(path).resolve().parents:
        include = [VM / "c" / d for d in ("include", "journal", "test")]
        include += [VM / "tfm" / d for d in ("include", "hal", "partition")] + [SAMPLES / "tfm"]
        flags.append("-DCL_TFM_TEST_HOOKS=1")
    else:
        flags.append("-DCL_TEST_CATALOG=1")
    return [*flags, *(f"-I{d}" for d in include), "-isystem", str(mbedtls())]


# ------------------------------------------------------------------ the tools
def program(name):
    """A tool of the project's environment, at the version uv.lock names, and not one that's installed elsewhere."""
    folder = pathlib.Path(sys.executable).parent
    found = shutil.which(name, path=str(folder))
    if found is None:
        raise SystemExit(f"{name} is not in {folder}: run `uv sync`")
    return found


def text_of(path):
    return path.read_bytes().decode("utf-8").replace("\r\n", "\n")


def laid_out(path, text):
    """The text as clang-format lays it out, with the configuration of vm/ for the samples too."""
    r = subprocess.run([program("clang-format"), f"--style=file:{VM / '.clang-format'}", f"--assume-filename={path}"],
                       input=text.encode("utf-8"), capture_output=True, check=True)
    return r.stdout.decode("utf-8").replace("\r\n", "\n")


def tidy(path):
    """clang-tidy's findings for one source file and the headers it includes: {(file, line, rule, message)}."""
    r = subprocess.run([program("clang-tidy"), "--quiet", f"--config-file={VM / '.clang-tidy'}", str(path), "--",
                        *compile_flags(path)], capture_output=True, text=True, encoding="utf-8", errors="replace")
    found = set()
    lines = r.stdout.splitlines()
    for index, line in enumerate(lines):
        m = re.match(r"(.+?):(\d+):\d+: (warning|error): (.*) \[([\w.,-]+)\]$", line)
        if m is None:
            continue
        check = m[5].split(",")[0]
        if check == "readability-function-size" and only_try_locals(pathlib.Path(m[1]), int(m[2]), lines[index + 1:]):
            continue
        found.add((pathlib.Path(m[1]).resolve(), int(m[2]), TIDY_RULES.get(check, "CS-35"), f"{m[4]} [{check}]"))
    if r.returncode != 0 and not found:
        found.add((path.resolve(), 1, "CS-35", "clang-tidy failed: " + (r.stderr.strip().splitlines() or ["no message"])[-1]))
    return found


def only_try_locals(path, line, notes):
    """Whether a function is over the guideline for locals only because of TRY, whose hidden local clang-tidy counts."""
    exceeded = []
    for note in notes:
        if re.search(r":\d+:\d+: (warning|error): ", note):
            break
        m = re.search(r":\d+:\d+: note: (\d+) (\w+).*\(threshold (\d+)\)", note)
        if m is not None:
            exceeded.append((int(m[1]), m[2], int(m[3])))
    if len(exceeded) != 1 or exceeded[0][1] != "variables":
        return False
    count, _, threshold = exceeded[0]
    code = TOKEN.sub(blank, path.read_text(encoding="utf-8"))
    start = sum(len(text) + 1 for text in code.split("\n")[:line - 1])
    body = re.compile(r"^\{\n(.*?)^\}$", re.M | re.S).search(code, start)
    return body is not None and count - len(re.findall(r"\bTRY\(", body[1])) <= threshold


# ------------------------------------------------------------------ checks of our own
TOKEN = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)


def blank(match):
    return re.sub(r"[^\n]", " ", match[0])


def structs(code):
    """The (offset, text) of the members of every struct and union that is defined, without those nested in it."""
    for m in re.finditer(r"\b(?:struct|union)\b[^;{}()]*\{", code):
        depth, i = 1, m.end()
        members = []
        while depth and i < len(code):
            c = code[i]
            depth += {"{": 1, "}": -1}.get(c, 0)
            members.append(c if depth == 1 or c == "\n" else " ")
            i += 1
        yield m.end(), "".join(members)


def member_findings(code):
    for start, members in structs(code):
        offset = start
        for member in members.split(";"):
            at = offset + len(member) - len(member.lstrip())
            offset += len(member) + 1
            declaration = re.sub(r"\([^()]*\)|\[[^\]]*\]", "", member.strip())
            if not declaration:
                continue
            if "," in declaration:
                yield at, "CS-9", "one struct member per line"
            for name in re.findall(r"(\w+)\s*(?=,|:|$)", declaration):
                if len(name) < 3 and not name.isdigit() and name not in SHORT_NAMES:
                    yield at, "CS-15", f"the struct member {name!r} has no real name"


def macro_findings(code):
    for m in re.finditer(r"^#define (\w+)\((?:[^\n]*\\\n)*[^\n]*", code, re.M):
        if re.search(r"\b(return|goto|break|continue)\b", m[0]) and m[1] not in LEAVING_MACROS:
            yield m.start(), "CS-23", f"the macro {m[1]} leaves the function, or a loop"


def nesting_findings(code):
    """Functions whose blocks nest too deep. A function's body is between a brace alone in the first column and another."""
    for m in re.finditer(r"^\{\n(.*?)^\}$", code, re.M | re.S):
        depth = deepest = 0
        for c in m[1]:
            depth += {"{": 1, "}": -1}.get(c, 0)
            deepest = max(deepest, depth)
        if deepest > MAX_NESTING:
            signature = code.rfind("\n\n", 0, m.start()) + 1
            first = re.compile(r"^\S.*\(", re.M).search(code, signature, m.start())
            yield (first or m).start(), "CS-3", f"blocks nest {deepest} deep in this function"


def comment_findings(text, code):
    for m in TOKEN.finditer(text):
        comment = m[0]
        if comment.startswith("//"):
            yield m.start(), "CS-39", "a // comment"
        if not comment.startswith("/*"):
            continue
        if re.search(r"-{5}|={5}|\*{5}", comment):
            yield m.start(), "CS-39", "a banner"
        before = code[code.rfind("\n", 0, m.start()) + 1:m.start()].strip()
        after = code[m.end():].split("\n", 1)[0].strip()
        if (before or after) and not before.startswith("#") and after != "\\":
            yield m.start(), "CS-39", "a comment beside code"
        if "NOLINT" in comment and not re.search(r"NOLINT\w*\([\w.,\s-]+\): \w", comment):
            yield m.start(), "CS-40", "an exception without a reason: write NOLINTNEXTLINE(check): why"


def line_findings(text, code):
    offset = 0
    for line, masked in zip(text.split("\n"), code.split("\n")):
        if len(line.expandtabs(TAB)) > MAX_COLUMNS:
            yield offset, "CS-13", f"over {MAX_COLUMNS} columns"
        if re.search(r"\bTRY\(", masked) and not re.match(r"\s*TRY\(|#define", masked):
            yield offset, "CS-23", "TRY stands alone on its line"
        m = re.match(r"(?:\w[\w\s*]*\W)?(\w{1,2})\([^;]*$", masked)
        if m and not line.startswith("#"):
            yield offset, "CS-15", f"the function {m[1]!r} has no real name"
        offset += len(line) + 1
    for m in re.finditer(r"^typedef\s+[^;{}()]*\*\s*\w+;", code, re.M):
        yield m.start(), "CS-24", "a typedef hides a pointer"


def own_findings(path, text):
    """Our own checks of one file. /* NOLINTNEXTLINE(CS-3): why */ allows an exception from them, as from clang-tidy's."""
    code = TOKEN.sub(blank, text)
    lines = text.split("\n")
    for findings in (member_findings(code), macro_findings(code), nesting_findings(code), comment_findings(text, code),
                     line_findings(text, code)):
        for offset, rule, message in findings:
            line = text.count("\n", 0, offset) + 1
            allowed = re.search(r"NOLINTNEXTLINE\(([^)]*)\)", lines[line - 2]) if line > 1 else None
            if allowed is None or rule not in re.split(r",\s*", allowed[1]):
                yield path.resolve(), line, rule, message


# ------------------------------------------------------------------ everything
def findings(files, pool):
    """{file: its findings}, for a list of paths. A header's come from the sources that include it."""
    result = {p.resolve(): set() for p in files}
    for batch in pool.map(tidy, [p for p in files if p.suffix == ".c"]):
        for finding in batch:
            if finding[0] in result:
                result[finding[0]].add(finding)
    for path in files:
        result[path.resolve()].update(own_findings(path, text_of(path)))
    return {p: sorted(found, key=lambda f: (f[1], f[2], f[3])) for p, found in result.items()}


def describe(found, limit):
    lines = [f"{f.name}:{line}: {rule}: {message}" for f, line, rule, message in found[:limit]]
    return "; ".join(lines) + (f"; and {len(found) - limit} more" if len(found) > limit else "")


def check_samples(check, pool):
    good, bad = SAMPLES / "good.c", SAMPLES / "bad.c"
    found = findings([good, bad], pool)
    check("the good sample has no finding", not found[good.resolve()], describe(found[good.resolve()], 5))
    check("the good sample is laid out", laid_out(good, text_of(good)) == text_of(good))
    lines = text_of(bad).split("\n")
    for line, text in enumerate(lines, 1):
        named = re.match(r"(?:\w|\}|\t).*?\bcs(\d\d)_\w+(?=[(;])", text)
        if named is None or "return" in text:
            continue
        # A function's findings are on any of its lines, or on the comment above it. A struct's are on its members, and
        # another type's or a member's on its own line.
        is_function = "(" in text
        last = next(i for i, other in enumerate(lines, 1) if i > line and other == "}") if is_function else line
        first = line - 1 if is_function or text.startswith("}") else line
        rules = {r for _, n, rs, _ in found[bad.resolve()] if first <= n <= last for r in rs.split(", ")}
        check(f"the bad sample: CS-{int(named[1])} on line {line}", f"CS-{int(named[1])}" in rules, str(sorted(rules)))
    for text, rule in (("a banner", "CS-39"), ("a // comment", "CS-39"), ("without a reason", "CS-40"), ("TRY stands alone", "CS-23"),
                       ("the macro LEAVE_IF", "CS-23")):
        check(f"the bad sample: {rule}, {text}", any(r == rule and text in m for _, _, r, m in found[bad.resolve()]))


def check_files(check, pool):
    files = c_files()
    unknown = NOT_YET - set(files)
    check("NOT_YET names files that exist", not unknown, ", ".join(sorted(unknown)))
    all_laid_out = pool.map(lambda path: laid_out(path, text_of(path)) == text_of(path), files.values())
    for name, is_laid_out in zip(files, all_laid_out):
        check(f"{name} is laid out", is_laid_out, f"run tests/c_style.py . --fix-layout vm/{name}")

    have_mbedtls = mbedtls().exists()
    checked = {n: p for n, p in files.items()
               if n.startswith(("c/", *TFM_CHECKED)) and not n.startswith(LAYOUT_ONLY)
               and (have_mbedtls or not needs_mbedtls(n))}
    found = findings(list(checked.values()), pool)
    for name, path in files.items():
        if name not in checked:
            if name.startswith(LAYOUT_ONLY):
                continue
            if name.startswith(("c/", *TFM_CHECKED)):
                print(f"SKIP {name} | it needs the headers of Mbed TLS: {cvm_backend.BUILD_HINT}")
            else:
                check(f"{name} isn't converted yet", name in NOT_YET, "clang-tidy has no headers of TF-M here")
            continue
        here = found[path.resolve()]
        if name in NOT_YET:
            check(f"{name} isn't converted yet", here, "it has no finding: take it off NOT_YET")
        else:
            check(f"{name} follows the rules", not here, describe(here, 5))


def main():
    ap = argparse.ArgumentParser(description="Check the C code against vm/c-style.md.")
    ap.add_argument("root", help="the repository root, as run_checks passes it")
    ap.add_argument("--show", nargs="+", type=pathlib.Path, metavar="FILE", help="print every finding in these files")
    ap.add_argument("--fix-layout", nargs="+", type=pathlib.Path, metavar="FILE", help="lay these files out")
    args = ap.parse_args()
    ok = True

    def check(name, passed, detail=""):
        nonlocal ok
        ok &= bool(passed)
        print("PASS" if passed else "FAIL", name, "" if passed else f"| {detail}")

    if args.fix_layout:
        for path in args.fix_layout:
            path.write_bytes(laid_out(path, text_of(path)).encode("utf-8"))
        return True
    with ThreadPoolExecutor(4) as pool:
        if args.show:
            for path in (p.resolve() for p in args.show):
                shown = findings([path, *(p for p in c_files().values() if p.suffix == ".c" and p.resolve() != path)]
                                 if path.suffix == ".h" else [path], pool)[path]
                for _, line, rule, message in shown:
                    print(f"{path.name}:{line}: {rule}: {message}")
            return True
        check_samples(check, pool)
        check_files(check, pool)
    print("ALL PASS" if ok else "FAILURES")
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
