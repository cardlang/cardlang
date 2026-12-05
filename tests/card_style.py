"""The applets follow language/style.md, run by tests/run_checks.py.

It reads every .card file of examples/ with the compiler's lexer, and the text for its comments and layout, and reports
what section 9 of the rules lists. Two samples test the check itself: tests/testdata/card-style/good.card has no
finding, and bad.card has a finding of every rule the check knows.

A file that doesn't follow the rules yet is in NOT_YET. It's checked all the same: a file that has nothing left to fix
must be taken off, so the list only gets shorter.

Usage: uv run python -I tests/card_style.py . [--show FILE ...]

--show prints every finding in the files named, listed or not.
"""
import argparse
import pathlib
import re
import sys

from cardlang import layout
from cardlang.front.lexcheck import LexError, lex

EXAMPLES = layout.at().examples
SAMPLES = layout.at().tests / "testdata" / "card-style"

# The files that still have to be converted, by their paths from examples/.
NOT_YET = {
    "device-vault/cbor.card",
    "device-vault/commands.card",
    "device-vault/constants.card",
    "device-vault/counters.card",
    "device-vault/entry.card",
    "device-vault/identity.card",
    "device-vault/pcrs.card",
    "device-vault/seal.card",
    "fido2/cbor.card",
    "fido2/constants.card",
    "fido2/credentials.card",
    "fido2/ctap.card",
    "fido2/iso7816-entry.card",
    "fido2/pin.card",
    "piv/admin.card",
    "piv/constants.card",
    "piv/iso7816-entry.card",
    "piv/keys.card",
    "piv/objects.card",
    "piv/pin.card",
}

# The guidelines of language/style.md.
MAX_FILE_LINES = 250
MAX_COLUMNS = 100
INDENT = 4
MAX_FUNCTION_LINES = 40
MAX_NESTING = 2
MAX_PARAMETERS = 5
MAX_LOCALS = 8
MAX_CONDITION_PARTS = 3
MIN_NAME = 3
# Short names that are whole words, or a specification's own (AS-15).
SHORT_NAMES = {"i", "x", "y", "z", "id", "iv"}
# The numbers that need no name (AS-18).
PLAIN_NUMBERS = {"0", "1"}

SNAKE = re.compile(r"[a-z][a-z0-9]*(?:_[a-z0-9]+)*\Z")
UPPER_SNAKE = re.compile(r"[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)*\Z")
PASCAL = re.compile(r"[A-Z][A-Za-z0-9]*\Z")
BANNER = re.compile(r"//\s*([-=*#/~])\1{3,}")
EXCEPTION = re.compile(r"//\s*(AS-\d+)(:?)\s*(.*)")
# Keywords after which the next block's brace opens a block, not a struct literal.
BLOCK_HEADS = {"if", "else", "while", "for", "transaction", "match"}
# Declarations whose numbers are their values: constants, errors and enums (AS-18).
VALUE_DECLARATIONS = {"const", "errors", "enum"}


class Finding(tuple):
    """A rule broken at a line: (line, rule, message)."""

    def __new__(cls, line, rule, message):
        return tuple.__new__(cls, (line, rule, message))


def layout_findings(lines):
    """AS-7, AS-8, AS-9, AS-11: the file's length and first comment, and its lines."""
    found = []
    if len(lines) > MAX_FILE_LINES:
        found.append(Finding(len(lines), "AS-7", f"{len(lines)} lines, more than {MAX_FILE_LINES}"))
    if not lines or not lines[0].startswith("//"):
        found.append(Finding(1, "AS-7", "the file doesn't start with a comment that says its topic"))
    for number, line in enumerate(lines, 1):
        indent = len(line) - len(line.lstrip(" "))
        if "\t" in line:
            found.append(Finding(number, "AS-8", "a tab"))
        elif line.strip() and indent % INDENT:
            found.append(Finding(number, "AS-8", f"indented by {indent}, not a multiple of {INDENT}"))
        if len(line) > MAX_COLUMNS:
            found.append(Finding(number, "AS-9", f"{len(line)} columns, more than {MAX_COLUMNS}"))
        if line != line.rstrip():
            found.append(Finding(number, "AS-12", "spaces at the end of the line"))
        if number > 1 and not line.strip() and not lines[number - 2].strip():
            found.append(Finding(number, "AS-11", "two blank lines in a row"))
    return found


def code_of(line):
    """The line without its comment. Byte strings may hold //, so they are skipped."""
    out = re.sub(r'b"(?:[^"\\]|\\.)*"', lambda m: " " * len(m.group()), line)
    at = out.find("//")
    return line if at < 0 else line[:at]


def comment_findings(lines):
    """AS-28, AS-29, AS-30: comments beside code, banners, TODOs, and exceptions without a reason."""
    found = []
    for number, line in enumerate(lines, 1):
        code = code_of(line)
        comment = line[len(code):].strip()
        if not comment:
            continue
        if code.strip() and not re.match(r"\s*(const\b|\w+\s*:\s*[\w\[\]]+\s*,?\s*$|\w+\s*=\s*\w+\s*;)", code):
            found.append(Finding(number, "AS-28", "a comment beside code"))
        if BANNER.match(comment):
            found.append(Finding(number, "AS-29", "a banner"))
        if "TODO" in comment:
            found.append(Finding(number, "AS-29", "a TODO"))
        exception = EXCEPTION.match(comment)
        if exception and not (exception.group(2) and exception.group(3)):
            found.append(Finding(number, "AS-30", f"an exception from {exception.group(1)} without a reason"))
    return found


def comment_above(lines, line):
    """The comment block that ends right above a line, as a list of its lines (none if there is none)."""
    block = []
    at = line - 2
    while at >= 0 and lines[at].strip().startswith("//"):
        block.insert(0, lines[at].strip())
        at -= 1
    return block


def matching(tokens, at):
    """The index of the token that closes the bracket at tokens[at]."""
    pairs = {"(": ")", "[": "]", "{": "}"}
    opening, depth = tokens[at][1], 0
    for index in range(at, len(tokens)):
        value = tokens[index][1] if tokens[index][0] == "p" else None
        if value == opening:
            depth += 1
        elif value == pairs[opening]:
            depth -= 1
            if depth == 0:
                return index
    return len(tokens) - 1


def name_finding(token, pattern, what):
    """AS-14 and AS-15 for a declared name."""
    name, line = token[1], token.pos[1]
    if not pattern.match(name):
        return Finding(line, "AS-14", f"{what} '{name}' isn't in {pattern_name(pattern)}")
    if len(name) < MIN_NAME and name not in SHORT_NAMES:
        return Finding(line, "AS-15", f"{what} '{name}' is too short to say what it holds")
    return None


def pattern_name(pattern):
    return {SNAKE: "snake_case", UPPER_SNAKE: "UPPER_SNAKE_CASE", PASCAL: "PascalCase"}[pattern]


def function_findings(tokens, start, lines):
    """AS-2, AS-3, AS-5, AS-6, AS-14, AS-15, AS-26 for the function or command whose keyword is tokens[start]."""
    found = []
    name = tokens[start + 1]
    line = tokens[start].pos[1]
    found.append(name_finding(name, SNAKE, "the function"))
    if not comment_above(lines, line):
        found.append(Finding(line, "AS-26", f"no comment above {name[1]}"))
    open_paren = start + 2
    close_paren = matching(tokens, open_paren)
    parameters = [tokens[i] for i in range(open_paren + 1, close_paren)
                  if tokens[i][0] == "id" and tokens[i + 1][1] == ":" and tokens[i - 1][1] in ("(", ",")]
    if len(parameters) > MAX_PARAMETERS:
        found.append(Finding(line, "AS-5", f"{len(parameters)} parameters, more than {MAX_PARAMETERS}"))
    found += [name_finding(p, SNAKE, "the parameter") for p in parameters]
    body = next(i for i in range(close_paren, len(tokens)) if tokens[i][1] == "{")
    end = matching(tokens, body)
    body_lines = tokens[end].pos[1] - tokens[body].pos[1] - 1
    if body_lines > MAX_FUNCTION_LINES:
        found.append(Finding(line, "AS-2", f"{body_lines} lines, more than {MAX_FUNCTION_LINES}"))
    found += body_findings(tokens, body, end, line)
    return [f for f in found if f], end


def body_findings(tokens, body, end, line):
    """AS-3, AS-5, AS-6, AS-14, AS-15 inside a function's body."""
    found = []
    locals_count = 0
    blocks = []
    deepest = 0
    pending_block = False
    statement_start = True
    for index in range(body + 1, end):
        kind, value = tokens[index]
        if kind == "kw" and value in BLOCK_HEADS and (statement_start or value == "if"):
            pending_block = value
        if kind == "kw" and value in ("if", "while", "require"):
            parts = condition_parts(tokens, index, end)
            if parts > MAX_CONDITION_PARTS:
                found.append(Finding(tokens[index].pos[1], "AS-6", f"a condition of {parts} parts"))
        if kind == "kw" and value in ("var", "for"):
            if value == "var":
                locals_count += 1
            found.append(name_finding(tokens[index + 1], SNAKE, "the local"))
        if value == "{" and kind == "p":
            is_block = bool(pending_block) or tokens[index - 1][1] == "=>"
            counts = is_block and pending_block != "match"
            blocks.append((is_block, counts))
            pending_block = False
            deepest = max(deepest, sum(1 for b in blocks if b[1]))
        elif value == "}" and kind == "p" and blocks:
            blocks.pop()
        statement_start = kind == "p" and value in (";", "{", "}")
    if deepest > MAX_NESTING:
        found.append(Finding(line, "AS-3", f"blocks nest {deepest} deep"))
    if locals_count > MAX_LOCALS:
        found.append(Finding(line, "AS-5", f"{locals_count} locals, more than {MAX_LOCALS}"))
    return found


def condition_parts(tokens, start, end):
    """How many parts a condition has: one more than its `and` and `or`, up to its block, `else` or `;`."""
    parts = 1
    for index in range(start + 1, end):
        kind, value = tokens[index]
        if value in ("{", ";") and kind == "p" or (kind == "kw" and value == "else"):
            break
        if kind == "kw" and value in ("and", "or"):
            parts += 1
    return parts


def declaration_findings(tokens):
    """AS-14, AS-15 for the top-level declarations, and AS-18 for numbers outside const, errors and enums."""
    found = []
    depth = 0
    declaration = None
    for index, token in enumerate(tokens):
        kind, value = token
        if depth == 0 and kind == "kw":
            declaration = value
            following = tokens[index + 1] if index + 1 < len(tokens) else None
            if value == "const":
                found.append(name_finding(following, UPPER_SNAKE, "the constant"))
            elif value in ("struct", "enum", "errors"):
                found.append(name_finding(following, PASCAL, f"the {value}"))
            elif value in ("persistent", "session"):
                found.append(name_finding(following, SNAKE, f"the {value} variable"))
        if kind == "p" and value == "{":
            depth += 1
            if depth == 1 and declaration in ("struct", "enum", "errors"):
                found += member_findings(tokens, index, declaration)
        elif kind == "p" and value == "}":
            depth -= 1
        if kind == "int" and value not in PLAIN_NUMBERS and declaration not in VALUE_DECLARATIONS:
            found.append(Finding(token.pos[1], "AS-18", f"the number {value}"))
    return [f for f in found if f]


def member_findings(tokens, brace, declaration):
    """AS-14 for the fields of a struct, and the variants of an enum or an errors set."""
    found = []
    end = matching(tokens, brace)
    for index in range(brace + 1, end):
        token = tokens[index]
        if token[0] != "id" or tokens[index - 1][1] not in ("{", ";", ","):
            continue
        if declaration == "struct":
            found.append(name_finding(token, SNAKE, "the field"))
        else:
            found.append(name_finding(token, PASCAL, "the variant"))
    return found


def excused(found, lines, functions):
    """The findings left after the exceptions (AS-30): a comment `// AS-n: why` above a function excuses AS-n in it,
    and above a line, AS-n on that line."""
    kept = []
    for finding in found:
        line, rule, _ = finding
        span = next(((first, last) for first, last in functions if first <= line <= last), (line, line))
        rules = {m.group(1) for c in comment_above(lines, span[0]) + comment_above(lines, line)
                 if (m := EXCEPTION.match(c)) and m.group(3)}
        if rule not in rules:
            kept.append(finding)
    return kept


def findings(path):
    """Every finding in one file, sorted by line."""
    data = path.read_bytes()
    lines = data.decode("utf-8").splitlines()
    try:
        tokens = lex(data, str(path))
    except LexError as error:
        return [Finding(error.where[1], "LEX", str(error))]
    found = layout_findings(lines) + comment_findings(lines) + declaration_findings(tokens)
    functions = []
    index = 0
    while index < len(tokens):
        if tokens[index][0] == "kw" and tokens[index][1] in ("function", "command"):
            in_function, end = function_findings(tokens, index, lines)
            found += in_function
            functions.append((tokens[index].pos[1], tokens[end].pos[1]))
            index = end
        index += 1
    return sorted(set(excused(found, lines, functions)))


def describe(found, limit=None):
    shown = found if limit is None else found[:limit]
    text = "; ".join(f"{line}: {rule}: {message}" for line, rule, message in shown)
    return text + (f"; and {len(found) - limit} more" if limit is not None and len(found) > limit else "")


def main():
    parser = argparse.ArgumentParser(description="Check the applets against language/style.md.")
    parser.add_argument("root", help="the repository root, as run_checks passes it")
    parser.add_argument("--show", nargs="+", type=pathlib.Path, metavar="FILE", help="print every finding in these files")
    args = parser.parse_args()
    if args.show:
        for path in args.show:
            for line, rule, message in findings(path):
                print(f"{path}:{line}: {rule}: {message}")
        return 0
    ok = True

    def check(name, passed, detail=""):
        nonlocal ok
        ok &= bool(passed)
        print(f"{'PASS' if passed else 'FAIL'} {name}" + (f" | {detail}" if detail and not passed else ""))

    good = findings(SAMPLES / "good.card")
    check("the good sample has no finding", not good, describe(good, 5))
    bad_rules = {rule for _, rule, _ in findings(SAMPLES / "bad.card")}
    known = {"AS-2", "AS-3", "AS-5", "AS-6", "AS-7", "AS-8", "AS-9", "AS-11", "AS-12", "AS-14", "AS-15", "AS-18",
             "AS-26", "AS-28", "AS-29", "AS-30"}
    check("the bad sample breaks every rule the check knows", bad_rules == known,
          f"missing {sorted(known - bad_rules)}, unexpected {sorted(bad_rules - known)}")

    files = {p.relative_to(EXAMPLES).as_posix(): p for p in sorted(EXAMPLES.glob("*/*.card"))}
    unknown = NOT_YET - set(files)
    check("NOT_YET names files that exist", not unknown, ", ".join(sorted(unknown)))
    for name, path in files.items():
        found = findings(path)
        if name in NOT_YET:
            check(f"{name} isn't converted yet", found, "it has no finding: take it off NOT_YET")
        else:
            check(f"{name} follows the rules", not found, describe(found, 5))
    print("ALL PASS" if ok else "FAILURES")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
