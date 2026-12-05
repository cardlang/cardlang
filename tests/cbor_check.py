"""The C VM's CBOR against the reference, src/cardlang/platform/testcbor.py, on random input, run by tests/run_checks.py.

A small program (testdata/cbor/program.card) calls each card.cbor API with the data of its request. Every answer must be the
reference's: the same length, the same bytes, or the same error. The data is:
- canonical items, nested up to 18 levels, where 16 is the most that validate takes;
- the same items with bytes changed, removed, added or swapped, which reaches every way for an item to be malformed;
- random bytes, and text that is nearly valid UTF-8.
It's read from the request and from persistent storage, which the C VM reads in chunks. The same numbers come every time.

Usage: uv run python -I tests/cbor_check.py . --backend cvm [--rounds N]
"""
import argparse
import random
import sys

from cardlang import layout
from cardlang.harness import backends
from cardlang.platform import testcbor

VALIDATE, SKIP, HEAD, WRITE_TEXT, WRITE_BYTES, WRITE_OTHER = range(1, 7)
WRITE_HEAD, WRITE_INT, WRITE_BOOL = 10, 11, 12
STORED = 0x80                                    # added to an operation: read the data from persistent storage
MAX_DATA = 250
MAX_RESPONSE = 300
EDGES = [0, 1, 23, 24, 25, 0x7F, 0x80, 0xFF, 0x100, 0x101, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF]
UTF8_BYTES = [0x00, 0x41, 0x7F, 0x80, 0x8F, 0x90, 0x9F, 0xA0, 0xBF, 0xC0, 0xC1, 0xC2, 0xDF, 0xE0, 0xE1, 0xEC, 0xED, 0xEE, 0xEF,
              0xF0, 0xF1, 0xF3, 0xF4, 0xF5, 0xFF]


# ------------------------------------------------------------------ the data
def head(major, value):
    """A head in its shortest form, for values of any size."""
    for additional, size in ((24, 1), (25, 2), (26, 4), (27, 8)):
        if value < 24:
            return bytes([major << 5 | value])
        if value < 1 << (8 * size):
            return bytes([major << 5 | additional]) + value.to_bytes(size, "big")
    raise ValueError(value)


def random_text(rng):
    chars = "az\u007f\u0080߿ࠀ퟿￿\U00010000\U0010ffff"
    return "".join(rng.choice(chars) for _ in range(rng.randint(0, 8))).encode("utf-8")


def random_item(rng, depth):
    """A canonical item that nests at most depth levels deeper."""
    kind = rng.randrange(8) if depth > 0 else rng.choice((0, 1, 2, 3, 7))
    if kind <= 1:
        return head(kind, rng.choice(EDGES + [rng.getrandbits(32), 1 << 32, rng.getrandbits(64)]))
    if kind == 2:
        data = rng.randbytes(rng.choice((0, 1, 5, 23, 24, 40)))
        return head(2, len(data)) + data
    if kind == 3:
        text = random_text(rng)
        return head(3, len(text)) + text
    if kind == 4:
        items = [random_item(rng, depth - 1) for _ in range(rng.randint(0, 4))]
        return head(4, len(items)) + b"".join(items)
    if kind == 5:
        keys = sorted({random_item(rng, min(depth - 1, 1)) for _ in range(rng.randint(0, 4))})
        return head(5, len(keys)) + b"".join(key + random_item(rng, depth - 1) for key in keys)
    if kind == 6:
        return head(6, rng.choice(EDGES)) + random_item(rng, depth - 1)
    return bytes([0xE0 | rng.randint(20, 23)])


def nested(rng, depth):
    """One item inside depth containers, each with that one item in it."""
    item = random_item(rng, 0)
    for _ in range(depth):
        item = rng.choice((b"\x81" + item, b"\xc1" + item, b"\xa1" + item + b"\x00", b"\xa1\x00" + item))
    return item


def damaged(rng, item):
    data = bytearray(item)
    for _ in range(rng.randint(1, 3)):
        at = rng.randrange(len(data) + 1)
        kind = rng.randrange(5)
        if kind == 0 and at < len(data):
            data[at] = rng.randrange(256)
        elif kind == 1 and at < len(data):
            data[at] ^= 1 << rng.randrange(8)
        elif kind == 2:
            del data[at:at + rng.randint(1, 3)]
        elif kind == 3:
            data[at:at] = rng.randbytes(rng.randint(1, 3))
        elif len(data) > 1:
            other = rng.randrange(len(data))
            at %= len(data)
            data[at], data[other] = data[other], data[at]
    return bytes(data)


def random_data(rng):
    kind = rng.randrange(10)
    if kind < 4:
        data = random_item(rng, rng.randint(0, 4))
    elif kind < 8:
        data = damaged(rng, random_item(rng, rng.randint(0, 4)))
    elif kind == 8:
        data = nested(rng, rng.randint(12, 18))
    else:
        data = bytes(rng.choice((rng.randrange(256), rng.choice((0x18, 0x19, 0x1A, 0x1B, 0x5B, 0x9B, 0xBB, 0xF9, 0xFF))))
                     for _ in range(rng.randint(0, 12)))
    return (data + rng.randbytes(rng.choice((0, 0, 3))))[:MAX_DATA]


def random_bytes_as_text(rng):
    kind = rng.randrange(3)
    if kind == 0:
        return random_text(rng)
    if kind == 1:
        return damaged(rng, random_text(rng))
    return bytes(rng.choice(UTF8_BYTES) for _ in range(rng.randint(0, 6)))


# ------------------------------------------------------------------ the answers
def expected(call, capacity):
    """The outcome that the reference gives for a call."""
    try:
        out = bytes(call())
    except testcbor.CborError as e:
        return ("err", "platform", e.kind)
    return ("ok", list(out)) if len(out) <= capacity else ("err", "platform", "Capacity")


def is_text(data):
    try:
        data.decode("utf-8")
        return True
    except UnicodeDecodeError:
        return False


def reference_head(data):
    major, argument, size = testcbor.head(data)
    return argument.to_bytes(4, "big") + size.to_bytes(4, "big") + bytes([testcbor.MAJORS.index(major)])


def write_string(major, data):
    if major not in ("Bytes", "Text") or (major == "Text" and not is_text(data)):
        raise testcbor.CborError("Malformed")
    return bytes(testcbor.write_head(major, len(data))) + data


READERS = {
    VALIDATE: lambda data: testcbor.validate(data).to_bytes(4, "big"),
    SKIP: lambda data: testcbor.skip(data).to_bytes(4, "big"),
    HEAD: reference_head,
}
WRITERS = {
    WRITE_TEXT: lambda data: write_string("Text", data),
    WRITE_BYTES: lambda data: write_string("Bytes", data),
    WRITE_OTHER: lambda data: write_string("Array", data),
}


def main():
    ap = argparse.ArgumentParser(description="Compare the C VM's CBOR with the reference.")
    ap.add_argument("root", help="the repository root, as run_checks passes it")
    ap.add_argument("--backend", default="cvm")
    ap.add_argument("--rounds", type=int, default=4000)
    args = ap.parse_args()
    card = backends.build(args.backend, [layout.at(args.root).tests / "testdata" / "cbor" / "program.card"])
    card.install()
    card.session_start()
    ok = True

    def compare(name, calls):
        """Runs (request, capacity, the reference's call) and reports the first differences, and how the answers spread."""
        nonlocal ok
        outcomes, wrong, count = {}, [], 0
        for request, capacity, call in calls:
            want, got = expected(call, capacity), card.command(request, capacity)
            count += 1
            kind = want[0] if want[0] == "ok" else want[2]
            outcomes[kind] = outcomes.get(kind, 0) + 1
            if got != want and len(wrong) < 3:
                wrong.append(f"{bytes(request).hex()} with room for {capacity}: {got}, and the reference says {want}")
        ok &= not wrong
        spread = ", ".join(f"{n} {k}" for k, n in sorted(outcomes.items()))
        print("FAIL" if wrong else "PASS", f"{name}: {count} calls ({spread})", "| " + "; ".join(wrong) if wrong else "")

    rng = random.Random(1)
    items = [random_data(rng) for _ in range(args.rounds)]
    texts = [random_bytes_as_text(rng) for _ in range(args.rounds // 2)]
    for name, operation in (("validate", VALIDATE), ("skip", SKIP), ("head", HEAD)):
        for place, flag in (("the request", 0), ("storage", STORED)):
            compare(f"{name}, from {place}", ((bytes([operation | flag]) + data, 9, lambda d=data: READERS[operation](d))
                                             for data in items))
    for place, flag in (("the request", 0), ("storage", STORED)):
        compare(f"write_string, from {place}",
                ((bytes([operation | flag]) + data, capacity, lambda d=data, o=operation: WRITERS[o](d))
                 for data in texts + items[:args.rounds // 4]
                 for operation in (WRITE_TEXT, WRITE_BYTES, WRITE_OTHER)
                 for capacity in (MAX_RESPONSE, len(data) + rng.randint(0, 2))))
    values = EDGES + [rng.getrandbits(32) for _ in range(50)] + list(range(19, 26))
    compare("write_head", ((bytes([WRITE_HEAD, major]) + value.to_bytes(4, "big"), capacity,
                            lambda m=major, v=value: testcbor.write_head(testcbor.MAJORS[m], v))
                           for major in range(8) for value in values for capacity in range(6)))
    compare("write_int", ((bytes([WRITE_INT]) + value.to_bytes(4, "big"), capacity,
                           lambda v=value: testcbor.write_int(v - (1 << 32) if v >> 31 else v))
                          for value in values for capacity in range(6)))
    compare("write_bool", ((bytes([WRITE_BOOL, value]), capacity, lambda v=value: [0xF5 if v else 0xF4])
                           for value in (0, 1) for capacity in (0, 1, 2)))
    print("ALL PASS" if ok else "FAILURES")
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
