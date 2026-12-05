"""The C VM's interpreter against the Python VM's, on generated programs, run by tests/run_checks.py.

The C VM's interpreter, in vm/c/src/vm.c, is a port of the Python VM's src/cardlang/pyvm/vm.py, instruction for
instruction. This check makes images directly, without the compiler: random programs of every instruction, each with
operands that a compiler may emit. The operand stack stays balanced, jumps land on instructions, and every address is
inside its region. Values, indexes, lengths, shift counts and divisors are chosen at the edges, so the instructions also
trap where vm/bytecode.md says they do. Each image is installed on both VMs, a session starts, and a few commands run.
Every outcome, response and budget used must be the same. A command ends by copying its locals, the session and the
persistent storage into the response, so their contents are compared too. The same programs come every time.

It also checks that the C VM's opcodes have the names and numbers of src/cardlang/bytecode/isa.py.

Usage: uv run python -I tests/interpreter_check.py . --backend cvm [--programs N]
"""
import argparse
import random
import re
import struct
import sys

from cardlang import layout
from cardlang.bytecode import isa
from cardlang.compiler import compiler
from cardlang.harness import cvm_backend
from cardlang.pyvm import card as pyvm_card

U8, U16, U32, I8 = (isa.TYPES[n] for n in ("u8", "u16", "u32", "i8"))
WIDTH = {t: isa.WIDTH[isa.TYPE_NAMES[t]] for t in isa.TYPE_NAMES}
SIGNED = {t for t in isa.TYPE_NAMES if isa.TYPE_NAMES[t] in isa.SIGNED}
CONST, PERSISTENT, SESSION, STACK, REQUEST, RESPONSE = (
    isa.REGIONS[n] for n in ("CONST", "PERSISTENT", "SESSION", "STACK", "REQUEST", "RESPONSE"))

# The command's frame: the frame header and the four parameters, the locals, then the operand stack.
LOCALS, LOCALS_SIZE = 24, 64
COUNTER = LOCALS + LOCALS_SIZE          # a loop's counter, which no other template writes
OPERANDS = COUNTER + 4
COMMAND_FRAME = OPERANDS + 64
# The helpers: f1 takes two cells and returns one, f2 takes one and returns nothing, f3 is the install handler.
HELPER_FRAME, HELPER_OPERANDS = 64, 32
SESSION_SIZE, PERSISTENT_SIZE, CONST_SIZE = 32, 128, 32
REQUEST_SIZE = 16                     # the program reads the request only this far; requests are longer
RESPONSE_SIZE = LOCALS_SIZE + SESSION_SIZE + PERSISTENT_SIZE
CBOR_VALIDATE = isa.NATIVE_NUMBERS["card.cbor.validate"]

# The programs whose image is also broken for the loader, in every way that broken_images knows.
LOADER_PROGRAMS = 40

EDGES = (0, 1, 2, 7, 8, 15, 16, 31, 32, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF,
         0x80000000, 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFF80, 0xFFFF8000)


def norm(value, t):
    bits = 8 * WIDTH[t]
    value &= (1 << bits) - 1
    if t in SIGNED and value >= 1 << (bits - 1):
        value -= 1 << bits
    return value & 0xFFFFFFFF


def ins(name, *operands):
    """One instruction; a relative operand is the offset itself."""
    return isa.encode(name, list(operands), rel_of=lambda offset: offset)


class Program:
    """A random program: its functions' code, built from templates that leave the operand stack as they found it."""

    def __init__(self, rng):
        self.rng = rng

    # ---- values and places
    def number(self, t=U32):
        rng = self.rng
        value = rng.choice(EDGES) if rng.random() < 0.6 else rng.getrandbits(rng.choice((4, 8, 16, 32)))
        return norm(value, t)

    def push(self, value):
        if value == 0 and self.rng.random() < 0.5:
            return ins("PUSH0")
        if value == 1 and self.rng.random() < 0.5:
            return ins("PUSH1")
        if value < 0x100 and self.rng.random() < 0.7:
            return ins("PUSH.B", value)
        if value < 0x10000 and self.rng.random() < 0.7:
            return ins("PUSH.H", value)
        return ins("PUSH.W", value)

    def position(self, last):
        """A number from 0 to last, at the edges more often, and now and then just past last."""
        rng = self.rng
        if rng.random() < 0.15:
            return last + rng.choice((1, 2))
        return rng.choice((0, last, rng.randrange(last + 1)))

    def local(self, width):
        return LOCALS + self.rng.randrange(LOCALS_SIZE - width + 1)

    def place(self, width, writable=True):
        """A region and an offset where width bytes fit, and how many bytes from there on are in the region."""
        rng = self.rng
        regions = [STACK, SESSION, PERSISTENT, RESPONSE] + ([] if writable else [CONST, REQUEST])
        region = rng.choice(regions)
        size = {STACK: LOCALS_SIZE, SESSION: SESSION_SIZE, PERSISTENT: PERSISTENT_SIZE, RESPONSE: RESPONSE_SIZE,
                CONST: CONST_SIZE, REQUEST: REQUEST_SIZE}[region]
        offset = rng.randrange(size - width + 1)
        start = LOCALS + offset if region == STACK else offset
        return region, start, size - offset

    def address(self, region, start):
        rng = self.rng
        if region == STACK and start < 0x100 and rng.random() < 0.4:
            return ins("ADDRF", start)
        if start < 0x10000 and rng.random() < 0.5:
            return ins("ADDRH", region, start)
        return ins("ADDR", region, start)

    def source(self, t):
        """Code that pushes one cell of type t."""
        rng = self.rng
        kind = rng.randrange(8)
        w = WIDTH[t]
        if kind <= 2:
            return self.push(self.number(t))
        if kind == 3:
            offset = self.local(w)
            if t == U32 and rng.random() < 0.5:
                return ins("LDFW", offset)
            if t == U8 and rng.random() < 0.5:
                return ins("LDFB", offset)
            return ins("LDF8", t, offset) if rng.random() < 0.5 else ins("LDF", t, offset)
        if kind == 4:
            return ins("LDS", t, rng.randrange(SESSION_SIZE - w + 1))
        if kind == 5:
            return ins("LDC", t, rng.randrange(CONST_SIZE - w + 1))
        if kind == 6:
            return ins("LDP", t, rng.randrange(PERSISTENT_SIZE - w + 1))
        region, start, _ = self.place(w, writable=False)
        return self.address(region, start) + ins("LDI", t)

    def sink(self, t=None):
        """Code that pops one cell, of type t if it's given."""
        rng = self.rng
        t = rng.choice(list(WIDTH)) if t is None else t
        w = WIDTH[t]
        kind = rng.randrange(6)
        if kind == 0:
            return ins("DROP")
        if kind == 1:
            offset = self.local(w)
            if t == U32 and rng.random() < 0.5:
                return ins("STFW", offset)
            if t == U8 and rng.random() < 0.5:
                return ins("STFB", offset)
            return ins("STF8", t, offset) if rng.random() < 0.5 else ins("STF", t, offset)
        if kind == 2:
            return ins("STS", t, rng.randrange(SESSION_SIZE - w + 1))
        if kind == 3:
            return ins("STP", t, rng.randrange(PERSISTENT_SIZE - w + 1))
        if kind == 4:
            # STI takes the address under the value.
            region, start, _ = self.place(w)
            return ins("STF", U32, LOCALS) + self.address(region, start) + ins("LDF", U32, LOCALS) + ins("STI", t)
        return self.branch_over(self.small(), condition_pushed=True)

    # ---- templates
    def binary(self):
        rng = self.rng
        t = rng.choice(list(WIDTH))
        name = rng.choice(("ADD", "SUB", "MUL", "DIV", "REM", "WADD", "WSUB", "WMUL", "CADD", "CSUB", "CMUL", "CDIV",
                           "CREM", "AND", "OR", "XOR", "SHL", "SHR", "EQ", "NE", "LT", "LE", "GT", "GE"))
        typed = isa.OPS[name][1] == "T"
        bits = 8 * WIDTH[t]
        shift = self.push(rng.choice((0, 1, bits - 1, bits, bits + 1, rng.randrange(40))))
        second = shift if name in ("SHL", "SHR") else self.source(t)
        first = self.source(t)
        if name in ("MUL", "CMUL") and rng.random() < 0.3:
            # Products that need more than 32 bits.
            first, second = (self.push(norm(rng.choice((0x10000, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF)), t))
                             for _ in range(2))
        code = first + second + (ins(name, t) if typed else ins(name))
        if name[0] == "C" and rng.random() < 0.6:
            return code + self.after_checked(t)
        return code + self.sink(t)

    def after_checked(self, t):
        """What a program does after a checked operation: looks at the outcome."""
        rng = self.rng
        kind = rng.randrange(5)
        store = self.sink(t)
        if kind == 0:
            return ins("JERR8", len(store)) + store if len(store) < 128 else ins("JERR", len(store)) + store
        if kind == 1:
            return ins("JERRIS", isa.CAT_PLATFORM, rng.choice((1, 2, 3, 4)), len(store)) + store
        if kind == 2:
            return ins("JERRCAT", rng.choice((0, 1, 2)), len(store)) + store
        if kind == 3:
            # Into a local, which the response shows.
            return ins("DROP") + ins("ERRGET") + ins("STFW", self.local(4))
        return ins("DROP") + ins("ERRCODE") + ins("STF", U16, self.local(2))

    def unary(self):
        rng = self.rng
        t = rng.choice(list(WIDTH))
        name = rng.choice(("NEG", "CNEG", "INV", "TRUNC", "BNOT", "CCONVERT"))
        if name == "BNOT":
            return self.push(rng.randrange(2)) + ins("BNOT") + self.sink()
        if name == "CCONVERT":
            target = rng.choice(list(WIDTH))
            code = self.source(t) + ins("CCONVERT", t, target)
            return code + (self.after_checked(target) if rng.random() < 0.6 else self.sink(target))
        if name == "TRUNC":
            return self.source(U32) + ins("TRUNC", t) + self.sink(t)
        code = self.source(t) + ins(name, t)
        return code + (self.after_checked(t) if name == "CNEG" else self.sink(t))

    def shuffle(self):
        rng = self.rng
        a, b = self.source(U32), self.source(U32)
        name = rng.choice(("DUP", "SWAP", "OVER", "DUP2", "DROP2"))
        if name == "DUP":
            return a + ins("DUP") + self.sink() + self.sink()
        if name == "DROP2":
            return a + b + ins("DROP2")
        results = {"SWAP": 2, "OVER": 3, "DUP2": 4}[name]
        return a + b + ins(name) + b"".join(self.sink() for _ in range(results))

    def indirect(self):
        rng = self.rng
        t = rng.choice(list(WIDTH))
        w = WIDTH[t]
        kind = rng.randrange(4)
        if kind == 0:
            region, start, room = self.place(w, writable=False)
            field = rng.randrange(room - w + 1)
            return self.address(region, start) + ins("FIELD", field) + ins("LDI", t) + self.sink(t)
        if kind == 1:
            region, start, _ = self.place(w)
            return self.address(region, start) + self.source(t) + ins("STI", t)
        # An array of count elements of size bytes; an index at the edges.
        size = rng.randrange(w, 9)
        region, start, room = self.place(size, writable=kind == 3)
        count = rng.randrange(1, room // size + 1)
        index = self.position(count - 1)
        if kind == 2:
            code = self.address(region, start) + self.push(index) + ins("INDEX", size, count)
        else:
            code = self.address(region, start) + self.push(count) + self.push(index) + ins("INDEXV", size)
        return code + ins("LDI", t) + self.sink(t)

    def view(self, size, writable):
        """A view of whole elements: code that pushes its address and length, and the length."""
        region, start, room = self.place(size, writable)
        length = self.rng.randrange(0, room // size + 1)
        return self.address(region, start) + self.push(length), length

    def blocks(self):
        rng = self.rng
        name = rng.choice(("COPY", "COPYV", "FILL", "FILLB", "ZERO", "WIPE", "WIPEV", "EQUAL", "COMPARE", "ENCODE",
                           "DECODE", "SLICE", "SLICEF", "SLICEFK", "VIEW"))
        if name == "COPY":
            n = rng.randrange(0, 33)
            d, dstart, droom = self.place(1)
            s, sstart, sroom = self.place(1, writable=False)
            n = min(n, droom, sroom)
            return self.address(d, dstart) + self.address(s, sstart) + ins("COPY", n)
        if name in ("COPYV", "EQUAL", "COMPARE"):
            size = WIDTH[rng.choice(list(WIDTH))] if name == "COMPARE" else rng.randrange(1, 5)
            first, n = self.view(size, writable=name == "COPYV")
            second, m = self.view(size, writable=False)
            if name == "COPYV":
                return first + second + ins("COPYV", size)
            if name == "COMPARE":
                t = rng.choice([x for x in WIDTH if WIDTH[x] == size])
                return first + second + ins("COMPARE", t) + self.sink(I8)
            return first + second + ins("EQUAL", size) + self.sink()
        if name == "FILL":
            t = rng.choice(list(WIDTH))
            region, start, room = self.place(WIDTH[t])
            if rng.random() < 0.3:
                # Persistent storage is written in chunks of whole patterns: more than one of them.
                region, start, room = PERSISTENT, rng.randrange(8), PERSISTENT_SIZE - 8
            count = min(self.position(room // WIDTH[t]), room // WIDTH[t])
            return self.address(region, start) + self.source(t) + ins("FILL", t, count)
        if name == "FILLB":
            size = rng.randrange(1, 9)
            d, dstart, droom = self.place(size)
            s, sstart, _ = self.place(size, writable=False)
            count = rng.randrange(0, droom // size + 1)
            return self.address(d, dstart) + self.address(s, sstart) + ins("FILLB", size, count)
        if name in ("ZERO", "WIPE"):
            region, start, room = self.place(1)
            return self.address(region, start) + ins(name, rng.randrange(0, room + 1))
        if name == "WIPEV":
            size = rng.randrange(1, 5)
            code, _ = self.view(size, writable=True)
            return code + ins("WIPEV", size)
        if name == "ENCODE":
            t = rng.choice(list(WIDTH))
            region, start, _ = self.place(WIDTH[t])
            return self.address(region, start) + self.source(t) + ins("ENCODE", t, rng.randrange(2))
        if name == "DECODE":
            t = rng.choice(list(WIDTH))
            region, start, _ = self.place(WIDTH[t], writable=False)
            # Any other length traps before anything is read.
            length = WIDTH[t] if rng.random() < 0.8 else rng.randrange(5)
            return self.address(region, start) + self.push(length) + ins("DECODE", t, rng.randrange(2)) + self.sink(t)
        if name == "SLICE":
            size = rng.randrange(1, 5)
            code, n = self.view(size, writable=False)
            s = self.position(n)
            e = self.position(n) if self.rng.random() < 0.3 else max(s, self.position(n))
            return code + self.push(s) + self.push(e) + ins("SLICE", size) + self.sink() + self.sink()
        if name in ("SLICEF", "SLICEFK"):
            size = rng.randrange(1, 5)
            code, n = self.view(size, writable=False)
            base = LOCALS + 4 * rng.randrange(LOCALS_SIZE // 4 - 2)
            # The view's two cells go to base and base + 4; the length was pushed last.
            code += ins("STFW", base + 4) + ins("STFW", base)
            s = self.position(n)
            if name == "SLICEFK":
                return code + ins("SLICEFK", size, base, min(s, 255)) + self.sink() + self.sink()
            start = LOCALS + 4 * rng.randrange(LOCALS_SIZE // 4)
            while base <= start < base + 8:
                start = LOCALS + 4 * rng.randrange(LOCALS_SIZE // 4)
            code += self.push(s) + ins("STFW", start)
            return code + ins("SLICEF", size, base, start) + self.sink() + self.sink()
        return ins("VIEW", self.number()) + self.sink()

    def deep(self):
        """A longer expression: several values on the stack at once, then folded into one."""
        rng = self.rng
        t = rng.choice(list(WIDTH))
        count = rng.randrange(4, 8)
        code = b"".join(self.source(t) for _ in range(count))
        for _ in range(count - 1):
            code += ins(rng.choice(("WADD", "WSUB", "WMUL")), t) if rng.random() < 0.7 else ins(rng.choice(("AND", "XOR")))
        return code + self.sink(t)

    def small(self):
        """A block of a few instructions that leaves the stack as it found it."""
        return self.rng.choice((self.binary, self.unary, self.shuffle, self.indirect))()

    def branch_over(self, body, condition_pushed=False):
        """A conditional jump over body. The condition is pushed here, unless it already is."""
        rng = self.rng
        code = b"" if condition_pushed else self.source(rng.choice(list(WIDTH)))
        kind = rng.randrange(3) if not condition_pushed else 0
        if kind == 1:
            return code + ins(rng.choice(("JEQI8", "JNEI8")), rng.randrange(256), len(body)) + body \
                if len(body) < 128 else code + ins("JZ", len(body)) + body
        if kind == 2:
            t = rng.choice(list(WIDTH))
            constant = norm(rng.choice(EDGES), U8)
            name = rng.choice(("JLTI8", "JLEI8", "JGTI8", "JGEI8"))
            return code + ins(name, t, constant, len(body)) + body if len(body) < 128 else code + ins("JNZ", len(body)) + body
        if len(body) < 128 and rng.random() < 0.5:
            return code + ins(rng.choice(("JZ8", "JNZ8")), len(body)) + body
        return code + ins(rng.choice(("JZ", "JNZ")), len(body)) + body

    def control(self):
        rng = self.rng
        kind = rng.randrange(4)
        if kind == 0:
            return self.branch_over(self.small())
        if kind == 1:
            # Dead code after a jump.
            body = self.small()
            return ins("JMP8", len(body)) + body if len(body) < 128 and rng.random() < 0.5 else ins("JMP", len(body)) + body
        if kind == 2:
            # A loop that runs a counter in a local down to zero.
            counter = COUNTER
            body = self.small()
            step = ins("LDFW", counter) + ins("PUSH1") + ins("WSUB", U32) + ins("DUP") + ins("STFW", counter)
            loop = body + step
            back = -(len(loop) + 3)
            start = self.push(rng.randrange(1, 6)) + ins("STFW", counter)
            kind = rng.randrange(3)
            if kind == 1 and len(loop) + 2 <= 128:
                return start + loop + ins("JNZ8", -(len(loop) + 2))
            if kind == 2 and len(loop) + 4 <= 128:
                # Out of the loop when the counter is zero, and back to its start otherwise.
                return start + loop + ins("JZ8", 2) + ins("JMP8", -(len(loop) + 4))
            return start + loop + ins("JNZ", back)
        # A switch: each case jumps to the end, except the last.
        cases = [self.small() for _ in range(rng.randrange(1, 4))]
        ends, offsets, at = [], [], 0
        bodies = []
        total = sum(len(c) + 3 for c in cases[:-1]) + len(cases[-1])
        for i, body in enumerate(cases):
            offsets.append(at)
            at += len(body)
            if i < len(cases) - 1:
                at += 3
                body = body + ins("JMP", total - at)
            bodies.append(body)
        table = bytes([isa.OPS["SWITCH"][0]]) + struct.pack("<H", len(cases)) + b"".join(
            struct.pack("<h", o) for o in offsets)
        return self.push(rng.randrange(len(cases))) + table + b"".join(bodies)

    def call(self):
        rng = self.rng
        # After a deep expression, cells are left where the callee's locals will be, which the call must zero.
        before = self.deep() if rng.random() < 0.5 else b""
        code = before + self.source(U32) + self.source(U32) + ins("CALL", 1)
        kind = rng.randrange(3)
        if kind == 0:
            # Into a local, which the response shows.
            return code + ins("STFW", self.local(4))
        if kind == 1:
            return code + self.after_checked(U32)
        return code + ins("DROP") + self.source(U32) + ins("CALL", 2)

    def transaction(self):
        rng = self.rng
        body = b"".join(rng.choice((self.binary, self.indirect, self.blocks))() for _ in range(rng.randrange(1, 4)))
        return ins("TXN.BEGIN") + body + ins(rng.choice(("TXN.COMMIT", "TXN.COMMIT", "TXN.ABORT")))

    def native(self):
        rng = self.rng
        region, start, room = self.place(1, writable=False)
        code = self.address(region, start) + self.push(rng.randrange(0, min(room, 20) + 1)) + ins("NATIVE", CBOR_VALIDATE)
        return code + self.after_checked(U32)

    def block(self):
        rng = self.rng
        return rng.choice((self.binary, self.binary, self.unary, self.shuffle, self.deep, self.indirect, self.indirect, self.blocks,
                           self.blocks, self.blocks, self.control, self.control, self.call, self.transaction,
                           self.native))()

    # ---- functions
    def command(self):
        rng = self.rng
        code = b"".join(self.block() for _ in range(rng.randrange(4, 16)))
        end = rng.randrange(12)
        if end == 0:
            return code + ins("ERR", isa.CAT_APP, rng.randrange(1, 300))
        if end == 2:
            return code + self.push(rng.choice((isa.CAT_APP << 16 | 7, isa.CAT_PLATFORM << 16 | 0x14))) + ins("ERRRAISE")
        # The locals, the session and the persistent storage, into the response.
        dump = (ins("ADDR", RESPONSE, 0) + ins("ADDR", STACK, LOCALS) + ins("COPY", LOCALS_SIZE)
                + ins("ADDR", RESPONSE, LOCALS_SIZE) + ins("ADDR", SESSION, 0) + ins("COPY", SESSION_SIZE)
                + ins("ADDR", RESPONSE, LOCALS_SIZE + SESSION_SIZE) + ins("ADDR", PERSISTENT, 0)
                + ins("COPY", PERSISTENT_SIZE) + self.push(RESPONSE_SIZE) + ins("RETV"))
        if end == 1:
            # A checked addition, whose error is forwarded.
            normal = ins("DROP") + dump
            return code + self.source(U8) + self.source(U8) + ins("CADD", U8) + ins("JERR", len(normal)) + normal + ins("FWD")
        return code + dump

    def helper_with_result(self):
        """f1(a: u32, b: u32) -> u32, or an error."""
        rng = self.rng
        kind = rng.choice((0, 1, 2, 3, 4, 5, 5, 5))
        t = rng.choice(list(WIDTH))
        args = ins("LDFW", 8) + ins("TRUNC", t) + ins("LDFW", 12) + ins("TRUNC", t)
        if kind == 0:
            return ins("ERR", rng.choice((isa.CAT_APP, isa.CAT_PLATFORM)), rng.randrange(1, 40))
        if kind == 1:
            return args + ins(rng.choice(("CADD", "CSUB", "CMUL", "CDIV")), t) + ins("JERR8", 1) + ins("RETV") + ins("FWD")
        if kind == 2:
            return args + ins(rng.choice(("ADD", "MUL", "DIV", "SHL")), t) + ins("RETV")
        if kind == 3:
            return ins("LDFW", 8) + ins("CALL", 2) + ins("LDFW", 12) + ins("RETV")
        if kind == 5:
            # A local that nothing wrote: zero (BC-25).
            return ins("LDF", rng.choice(list(WIDTH)), 16 + rng.randrange(13)) + ins("RETV")
        return self.push(rng.choice((isa.CAT_APP << 16 | 3, isa.CAT_PLATFORM << 16 | 0x13))) + ins("ERRRAISE")

    def helper_without_result(self):
        """f2(a: u32): keeps a in the session."""
        offset = self.rng.randrange(SESSION_SIZE - 3)
        return ins("LDFW", 8) + ins("STS", U32, offset) + ins("RET")

    def install_handler(self):
        """f3: writes the persistent storage."""
        rng = self.rng
        code = b"".join(ins("PUSH.W", self.number()) + ins("STP", U32, 4 * i) for i in range(rng.randrange(1, 5)))
        return code + ins("RET")

    def image(self):
        rng = self.rng
        functions = [  # code, frame size, argument count, payload, operand base
            (self.command(), COMMAND_FRAME, 4, 1, OPERANDS),
            (self.helper_with_result(), HELPER_FRAME, 2, 1, HELPER_OPERANDS),
            (self.helper_without_result(), HELPER_FRAME, 1, 0, HELPER_OPERANDS),
            (self.install_handler(), HELPER_FRAME, 0, 0, HELPER_OPERANDS),
        ]
        code, table = b"", b""
        for body, frame, argc, payload, operands in functions:
            table += isa.FUNC.pack(len(code), frame, argc, payload, operands)
            code += body
        imports = struct.pack("<H", CBOR_VALIDATE)
        const = bytes(rng.getrandbits(8) for _ in range(CONST_SIZE))
        stack = COMMAND_FRAME + 2 * HELPER_FRAME
        functions_off = isa.HEADER.size
        imports_off = functions_off + len(table)
        const_off = imports_off + len(imports)
        code_off = const_off + len(const)
        size = code_off + len(code)
        install = 3 if rng.random() < 0.5 else isa.NONE_ENTRY
        header = isa.HEADER.pack(isa.MAGIC, isa.FORMAT, 1, 0, size, PERSISTENT_SIZE, SESSION_SIZE, stack, PERSISTENT_SIZE,
                                 len(functions), 0, install, isa.NONE_ENTRY, isa.NONE_ENTRY, 1, functions_off,
                                 imports_off, const_off, len(const), code_off, len(code), 0, 0, bytes(32))
        return header + table + imports + const + code


def broken_images(image, rng):
    """Images with one or two of the checks of IMG-11 failing, and what the loader must say: the first check that
    fails, in the order of IMG-11."""
    h = list(isa.HEADER.unpack_from(image, 0))
    # The fields of isa.HEADER, by name.
    field = {name: i for i, name in enumerate((
        "magic", "format", "profile", "binding", "image_size", "persistent_size", "session_size", "stack_need",
        "max_atomic", "function_count", "entry_command", "entry_install", "entry_session_start", "entry_select",
        "import_count", "functions_offset", "imports_offset", "const_offset", "const_size", "code_offset", "code_size",
        "debug_offset", "debug_size", "fingerprint"))}
    huge = 0x7FFFFFFF

    def with_fields(**changes):
        fields = list(h)
        for name, value in changes.items():
            fields[field[name]] = value
        return isa.HEADER.pack(*fields) + image[isa.HEADER.size:]

    def with_bytes(at, data, base=None):
        base = image if base is None else base
        return base[:at] + data + base[at + len(data):]

    functions = h[field["functions_offset"]]
    imports = h[field["imports_offset"]]
    count = h[field["function_count"]]
    # One function's code before the one before it, or past the code's end.
    second_code = isa.FUNC.unpack_from(image, functions + isa.FUNC.size)[0]
    third = functions + 2 * isa.FUNC.size
    unordered = with_bytes(third, struct.pack("<I", second_code - 1)) if rng.random() < 0.5 else \
        with_bytes(third, struct.pack("<I", h[field["code_size"]] + 1))
    unknown_native = with_bytes(imports, struct.pack("<H", 999))
    cases = [
        (image, "OK"),
        (image[:isa.HEADER.size - 1], "FORMAT"),
        (with_bytes(0, b"CLVX"), "FORMAT"),
        (with_fields(format=2), "FORMAT"),
        (with_fields(profile=2), "PROFILE"),
        (with_fields(image_size=len(image) + 1), "LAYOUT"),
        (with_fields(function_count=0), "LAYOUT"),
        (with_fields(functions_offset=len(image)), "LAYOUT"),
        (with_fields(imports_offset=len(image) - 1), "LAYOUT"),
        (with_fields(const_size=huge), "LAYOUT"),
        (with_fields(code_offset=len(image) + 1), "LAYOUT"),
        (with_fields(code_size=len(image)), "LAYOUT"),
        (with_fields(entry_install=count), "LAYOUT"),
        (with_fields(entry_command=isa.NONE_ENTRY), "LAYOUT"),
        (unordered, "LAYOUT"),
        (with_fields(persistent_size=huge), "STORAGE"),
        (with_fields(max_atomic=huge), "ATOMIC"),
        (unknown_native, "NATIVE"),
        # The first check that fails decides.
        (with_fields(profile=2, function_count=0), "PROFILE"),
        (with_fields(format=2, profile=2), "FORMAT"),
        (with_fields(code_size=len(image), persistent_size=huge), "LAYOUT"),
        (with_fields(persistent_size=huge, max_atomic=huge), "STORAGE"),
        (with_bytes(imports, struct.pack("<H", 999), with_fields(max_atomic=huge)), "ATOMIC"),
        (with_bytes(imports, struct.pack("<H", 999), unordered), "NATIVE"),
    ]
    return cases


def opcode_enum(root):
    """The C VM's opcodes, {name: value}, from the enum in vm/c/src where they're named OP_<name>."""
    found = {}
    for path in sorted((layout.at(root).vm_c / "src").glob("*.[ch]")):
        for name, value in re.findall(r"^\s*OP_(\w+) = (0x[0-9A-Fa-f]+),", path.read_text(encoding="utf-8"), re.M):
            found[name] = int(value, 16)
    return found


def budget_used(card):
    if hasattr(card, "budget_used"):
        return card.budget_used()
    return card.ctx.budget_cfg - card.ctx.budget


def main():
    ap = argparse.ArgumentParser(description="Compare the C VM's interpreter with the Python VM's.")
    ap.add_argument("root", help="the repository root, as run_checks passes it")
    ap.add_argument("--backend", default="cvm", choices=("cvm", "cvmj"))
    ap.add_argument("--programs", type=int, default=2000)
    ap.add_argument("--commands", type=int, default=3)
    args = ap.parse_args()
    rng = random.Random(1)
    real_compile = compiler.compile_image
    wrong, outcomes, entries = [], {}, 0
    wrong_loads, loads = [], 0
    for number in range(args.programs):
        image = Program(rng).image()
        if number < LOADER_PROGRAMS:
            for broken, expected in broken_images(image, random.Random(number)):
                status = cvm_backend.load_status(broken)
                loads += 1
                if status != expected and len(wrong_loads) < 5:
                    wrong_loads.append(f"program {number}: {expected} expected, {status}")
        budget = rng.choice((1_000_000, 1_000_000, 1_000_000, rng.randrange(20, 400)))
        compiler.compile_image = lambda *_: image
        try:
            cards = [pyvm_card.VmCard([], budget=budget),
                     cvm_backend.CvmCard([], budget=budget, journal=args.backend == "cvmj")]
        finally:
            compiler.compile_image = real_compile
        steps = [("install", lambda c: c.install()), ("session", lambda c: c.session_start())]
        for i in range(args.commands):
            request = bytes(rng.getrandbits(8) for _ in range(REQUEST_SIZE + rng.randrange(16)))
            steps.append((f"command {i}", lambda c, r=request: c.command(list(r), RESPONSE_SIZE)))
        for step, run in steps:
            # Only a command always runs code, and so has a budget to compare.
            answers = [(run(card), budget_used(card) if step.startswith("command") else None) for card in cards]
            entries += 1
            kind = answers[0][0][0] if answers[0][0][0] != "trap" else answers[0][0][1]
            outcomes[kind] = outcomes.get(kind, 0) + 1
            if answers[0] != answers[1] and len(wrong) < 5:
                wrong.append(f"program {number}, {step}: the Python VM {answers[0]}, {args.backend} {answers[1]}")
    expected = {name.replace(".", "_"): code for name, (code, _) in isa.OPS.items()}
    enum = opcode_enum(args.root)
    same_opcodes = enum == expected
    print("PASS" if same_opcodes else "FAIL", "the C VM's opcodes are those of isa.py",
          "" if same_opcodes else f"| only in C: {sorted(set(enum.items()) - set(expected.items()))}; "
                                  f"only in isa.py: {sorted(set(expected.items()) - set(enum.items()))}")
    print("PASS" if not wrong_loads else "FAIL", f"the loader: {loads} broken images, the first check that fails",
          "| " + "; ".join(wrong_loads) if wrong_loads else "")
    ok = not wrong and same_opcodes and not wrong_loads
    print("PASS" if not wrong else "FAIL", f"{args.programs} programs, {entries} entries agree: outcome, response and budget",
          "| " + "; ".join(wrong) if wrong else "")
    print("PASS", "outcomes seen: " + ", ".join(f"{k} {v}" for k, v in sorted(outcomes.items(), key=str)))
    print("ALL PASS" if ok else "FAILURES")
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
