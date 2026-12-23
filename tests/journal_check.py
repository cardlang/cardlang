"""The storage journal's model (src/cardlang/journal/) against power cuts at every flash operation (ports/journal/README.md JNL-30).

For each layout and seed, a random sequence of operations runs against a model kept in memory. The sequence mixes
updates on their own and transactions, aborted updates and transactions, idle checkpoints, updates as large as the
atomic capacity, writes out of order, the same bytes written twice in one update, and a range written again inside
itself in one commit. Then:
- every cut point: the sequence runs again with the power cut at its first program or erase, then its second, and so on
  to the last. A cut program leaves its units old, new, garbage, or unstable; a cut erase leaves anything. On overwrite
  memory, a cut write leaves its lines old, new or random, some changing back and forth at later starts (JNL-31), and
  each cut point runs again three more times with its lines scripted: old at the next start and new from the one after,
  new then old, and random then new. Some runs cut the power again during the recovery that follows, once or three
  times in a row;
- failed read-backs: the sequence runs again with each program, in turn, reading back wrong, with no power cut, and
  some runs with a second failure soon after, or a power cut later. Some bits of a failed program don't take, and more
  may be lost by a later start (JNL-3);
- after every recovery the partitions must equal the model just before the change that was cut, or just after it, and
  that state must stay put through more starts, some of them cut, while weak bits fade (JNL-25). Two clean starts follow
  each such recovery at once, before a checkpoint can fold away what a record that changes later would bring back;
- failing closed: a lost log, another layout, and a page with no copy must make the journal fail, not format (JNL-24);
- forced cases, once for each kind of memory: a record written again, whose original is in one of two log sectors with
  the same number (JNL-8, JNL-10).

Usage: uv run python -I tests/journal_check.py [--seeds N] [--ops N] [--journal model|c] [--part I/N] [--trace]

`--journal c` checks the C journal (ports/journal/) instead of the Python model, through cffi; it needs the C VM's shared
library built. `--part 2/4` does every fourth run of each layout, starting with the second, so that four processes can
share the work: the four parts together do exactly the runs of the whole.

`--trace` adds a hash of every program and erase that the runs of a layout made: the addresses, the bytes and their order. Two
versions of the journal with the same hash did the same to the flash, power cuts and failures included. So a change that
must not change what the journal does can be proven with it, and the C journal can be compared with the model.
"""
import sys, random, argparse, hashlib
from cardlang.journal.flash import Flash, OverwriteMemory, PowerCut
from cardlang.journal.journal import Journal, Layout, Fatal, OK, OVERWRITE

LAYOUTS = {
    "small sectors, 8-byte units, one spare": dict(partitions=[24, 200, 40], sector_size=256, unit=8, log_sectors=4,
                                                   spares=1, staging=32, index_entries=24, allowance=10),
    "16-byte units, two spares, four log sectors": dict(partitions=[60, 150], sector_size=512, unit=16, log_sectors=4,
                                                         spares=2, staging=48, index_entries=16, allowance=8),
    "1-byte units, a small capacity": dict(partitions=[30, 30, 30], sector_size=256, unit=1, log_sectors=5, spares=1,
                                           staging=16, index_entries=12, allowance=6, capacity=150),
    "three spares, a large staging buffer": dict(partitions=[100, 20], sector_size=512, unit=4, log_sectors=4, spares=3,
                                                 staging=128, index_entries=20, allowance=8),
    "six log sectors, large transactions": dict(partitions=[300, 100], sector_size=256, unit=4, log_sectors=6, spares=1,
                                                staging=32, index_entries=40, allowance=16),
    # As on the MCX N947, whose flash driver programs 128-byte units: a record or a confirmation takes a whole unit.
    "128-byte units": dict(partitions=[200, 120], sector_size=1024, unit=128, log_sectors=4, spares=1,
                           staging=64, index_entries=16, allowance=8),
    # Overwrite memory: RRAM as on the nRF54L15, with 16-byte lines, and a memory with smaller lines (JNL-31).
    "overwrite memory, 16-byte lines": dict(partitions=[60, 150], sector_size=512, unit=16, log_sectors=4, spares=2,
                                            staging=48, index_entries=16, allowance=8, kind=OVERWRITE),
    "overwrite memory, 8-byte lines, three spares": dict(partitions=[100, 20, 40], sector_size=256, unit=8, log_sectors=5,
                                                         spares=3, staging=32, index_entries=20, allowance=8, kind=OVERWRITE),
}

class Failure(Exception):
    pass

class Traced:
    """Adds every program and erase to one hash, for --trace."""
    trace = hashlib.sha256()
    operations = 0

    def _record(self, *what):
        Traced.trace.update(repr(what).encode()); Traced.operations += 1

    def program(self, addr, data):
        self._record("program", addr, bytes(data)); super().program(addr, data)

    def erase(self, sector):
        self._record("erase", sector); super().erase(sector)

class TracedFlash(Traced, Flash):
    pass

class TracedOverwrite(Traced, OverwriteMemory):
    pass

def memory(lay, seed, drift=True, script=None):
    """A simulated memory of the layout's kind."""
    if lay.kind == OVERWRITE:
        return (TracedOverwrite if TRACE else OverwriteMemory)(lay.S, lay.sectors, lay.U, seed=seed, script=script)
    return (TracedFlash if TRACE else Flash)(lay.S, lay.sectors, lay.U, lay.E, seed=seed, drift=drift)

# ------------------------------------------------------------------ operations
def segments_cost(lay, writes):
    """An upper bound on the record bytes and segments some writes make (each write may start a new segment)."""
    size = segs = 0
    for _, data in writes:
        for i in range(0, len(data), lay.Z):
            size += lay.rup(20 + min(lay.Z, len(data) - i)); segs += 1
        size += lay.R; segs += 1                         # a buffer may split a write once more
    return size, segs

def gen_update(rng, lay, room):
    """One atomic update: (part, off, n, writes), its writes in the order they're made."""
    part = rng.randrange(len(lay.parts))
    size = lay.parts[part]
    kind = rng.random()
    if kind < 0.08:                                      # as large as the atomic capacity allows
        n = min(size, lay.atomic)
    else:
        n = rng.randint(1, min(size, 40, lay.atomic))
    off = rng.randrange(size - n + 1)
    data = bytes(rng.getrandbits(8) for _ in range(n))
    if kind < 0.08 or n < 2:
        writes = [(off, data)]
    elif kind < 0.3:                                     # out of order: the second half first
        h = rng.randint(1, n - 1)
        writes = [(off + h, data[h:]), (off, data[:h])]
    elif kind < 0.45:                                    # the same bytes twice, as two segments
        writes = [(off, data), (off, data)]
    elif kind < 0.6:                                     # a range, then part of it again
        a = rng.randrange(n); b = rng.randint(a + 1, n)
        writes = [(off, data), (off + a, bytes(rng.getrandbits(8) for _ in range(b - a)))]
    else:
        h = rng.randint(0, n)
        writes = [w for w in ((off, data[:h]), (off + h, data[h:])) if w[1]]
    cost, segs = segments_cost(lay, writes)
    if cost > room[0] or segs > room[1]:
        return None
    room[0] -= cost; room[1] -= segs
    return part, off, n, writes

def gen_ops(rng, lay, count):
    ops = []
    for _ in range(count):
        r = rng.random()
        room = [lay.T - lay.rup(16), lay.A]
        if r < 0.35:
            u = gen_update(rng, lay, room)
            if u: ops.append(("update", u))
        elif r < 0.7:
            ups = []
            for _ in range(rng.randint(1, 3)):
                u = gen_update(rng, lay, room)
                if u: ups.append((u, rng.random() < 0.15))
            if ups: ops.append(("txn", ups, rng.random() < 0.15))
        elif r < 0.8:                                    # an aborted update between committed ones
            ups = []
            for drop in (False, True, False):
                u = gen_update(rng, lay, room)
                if u: ups.append((u, drop))
            if ups: ops.append(("txn", ups, False))
        elif r < 0.9:                                    # as large as T and A allow
            ups = []
            for _ in range(12):
                u = gen_update(rng, lay, room)
                if u: ups.append((u, False))
            if ups: ops.append(("txn", ups, False))
        elif r < 0.95:
            ops.append(("idle",))
        else:
            ops.append(("checkpoint",))
    return ops

def run_update(j, u):
    part, off, n, writes = u
    st = j.update_begin(part, off, n)
    if st != OK: return st
    for o, data in writes:
        st = j.update_write(o, data)
        if st != OK: return st
    return OK

def run_op(j, op):
    if op[0] == "idle":
        j.idle(); return [OK]
    if op[0] == "checkpoint":
        j.checkpoint(); return [OK]
    if op[0] == "update":
        st = run_update(j, op[1])
        return [st if st != OK else j.update_end()]
    _, ups, abort = op
    j.txn_begin()
    sts = []
    for u, drop in ups:
        sts.append(run_update(j, u))
        if drop: j.update_abort()
        else: sts.append(j.update_end())
    if abort:
        j.txn_abort(); return sts
    sts.append(j.txn_commit())
    return sts

def effect(model, op):
    after = {p: bytearray(b) for p, b in model.items()}
    ups = [op[1]] if op[0] == "update" else [u for u, drop in op[1] if not drop] if op[0] == "txn" and not op[2] else []
    for part, _, _, writes in ups:
        for o, data in writes:
            after[part][o:o + len(data)] = data
    return after

# ------------------------------------------------------------------ runs
def snapshot(j, lay):
    return {p: bytearray(j.read(p, 0, size)) for p, size in enumerate(lay.parts)}

def start(f, lay, cuts, rng):
    """Start the journal, cutting the power during the first `cuts` recoveries."""
    for attempt in range(60):
        f.restart()
        if attempt < cuts:
            f.cut_at = f.ops + rng.randint(1, 40)
        try:
            j = Journal(f, lay)
            f.cut_at = None
            return j
        except PowerCut:
            f.cut_at = None
    raise Failure("recovery never finished")


def run(lay, ops, seed, cut_at=None, recovery_cuts=0, fail_at=(), journal_class=Journal, script=None):
    global Journal
    saved, Journal = Journal, journal_class
    try:
        return _run(lay, ops, seed, cut_at, recovery_cuts, fail_at, script)
    finally:
        Journal = saved

def _run(lay, ops, seed, cut_at, recovery_cuts, fail_at, script=None):
    rng = random.Random(seed * 7919 + (cut_at or 0) * 31 + sum(fail_at))
    f = memory(lay, seed * 31 + (cut_at or 0) + 7 * sum(fail_at), drift=DRIFT, script=script)
    f.cut_at, f.fail_at = cut_at, set(fail_at)
    zero = {p: bytearray(size) for p, size in enumerate(lay.parts)}
    try:
        j = Journal(f, lay)
    except Fatal:
        if len(fail_at) >= 2: return f.ops             # two failures while formatting: CL_FATAL is right
        raise
    except PowerCut:
        j = start(f, lay, recovery_cuts, rng)
        if snapshot(j, lay) != zero: raise Failure("a format cut short didn't give zeros")
    model = zero
    trouble = False
    aftermath = ([("restart",), ("restart",)] + gen_ops(random.Random(seed + 77), lay, 6) + [("restart",), ("checkpoint",)]
                 + gen_ops(random.Random(seed + 78), lay, 4))
    k = 0
    while k < len(ops) + (len(aftermath) if trouble else 0):
        op = ops[k] if k < len(ops) else aftermath[k - len(ops)]
        if op[0] == "restart":                           # a clean start: nothing may change (JNL-25)
            j = start(f, lay, 0, rng)
            if snapshot(j, lay) != model:
                raise Failure(f"op {k}: the state changed at a restart")
            k += 1
            continue
        before, after = model, effect(model, op)
        try:
            sts = run_op(j, op)
            if any(s != OK for s in sts):
                if fail_at and all(s in (OK, "commit_failed") for s in sts) and sts[-1] == "commit_failed":
                    pass                                 # two failures may fail a transaction, which then has no effect
                else:
                    raise Failure(f"op {k} {op[0]}: statuses {sts}")
            else:
                model = after
        except PowerCut:
            trouble = True
            j = start(f, lay, recovery_cuts, rng)
            state = snapshot(j, lay)
            if state != before and state != after:
                raise Failure(f"cut during op {k} ({op[0]}): neither before nor after")
            model = state
        except Fatal:
            trouble = True
            if len(fail_at) < 2: raise
            j = start(f, lay, 0, rng)                    # two failures may make a commit undecided: CL_FATAL
            state = snapshot(j, lay)
            if state != before and state != after:
                raise Failure(f"CL_FATAL during op {k} ({op[0]}): neither before nor after")
            model = state
        if snapshot(j, lay) != model:
            raise Failure(f"op {k} ({op[0]}): reads differ from the model")
        trouble = trouble or f.ops >= min(fail_at, default=f.ops + 1)
        k += 1
    for i in range(lay.L + 2):                           # it must stay put while unstable bits settle,
        j = start(f, lay, 1 if trouble and i % 2 else 0, rng)   # and through more cuts at later starts
        if snapshot(j, lay) != model:
            raise Failure("the state changed at a later start")
    return f.ops

# ------------------------------------------------------------------ failing closed (JNL-24)
def fail_closed(lay, ops, journal_class):
    """A lost log, another layout, and a page with no copy must give CL_FATAL, never a format."""
    results = []
    def expect_fatal(name, f, layout):
        f.restart()
        try:
            journal_class(f, layout)
            results.append(f"{name}: opened instead of failing")
        except Fatal:
            pass
    def prepared():
        f = memory(lay, 5)
        j = journal_class(f, lay)
        for op in ops[:12]:
            run_op(j, op)
        j.checkpoint()
        run_op(j, ("update", (0, 0, 1, [(0, b"\x5a")])))
        return f
    f = prepared()
    for s in lay.log: f.wipe(s)
    expect_fatal("a lost log", f, lay)
    f = prepared()
    cfg = {k: v for k, v in LAYOUTS_BY_ID[id(lay)].items()}
    cfg["staging"] = cfg["staging"] - 1
    expect_fatal("another layout", f, Layout(**cfg))
    f = prepared()
    for s in lay.base: f.wipe(s)
    expect_fatal("no copy of a page", f, lay)
    return results

# ------------------------------------------------------------------ forced cases
class FailsOnce:
    """A memory whose next segment, once armed, fails its read-back: its first byte doesn't take, until settle()."""
    armed = False
    failed = None

    def program(self, addr, data):
        super().program(addr, data)
        if self.armed and data[0] == SEGMENT_TYPE:
            self.armed, self.failed = False, (addr, bytes(data))
            self.mem[addr] = data[0] ^ 0x01
            self.unstable.pop(addr // self.unit, None)

    def settle(self):
        """The failed byte reads right from now on, as unstable bits may settle by a later start."""
        addr, data = self.failed
        self.mem[addr] = data[0]

def same_numbers(lay, journal_class):
    """JNL-8 allows two log sectors with one number: a header a cut left, read valid only at a later start, and a later
    sector that took its number. A record that failed its read-back and was written again names its original by number
    and place (JNL-10); recovery must find it in whichever of the two sectors holds it, or it counts the original and
    the copy twice, and the commit that covers them fails its count."""
    base = OverwriteMemory if lay.kind == OVERWRITE else Flash
    f = type("Forced", (FailsOnce, base), {})(lay.S, lay.sectors, lay.U)
    j = journal_class(f, lay)                            # formats: the log starts in its first sector
    f.restart()
    j = journal_class(f, lay)                            # a start: writing goes on in the second
    j.txn_begin()
    f.armed = True
    for off, data in ((0, b"DUPE"), (8, b"MORE")):
        j.update_begin(0, off, len(data)); j.update_write(off, data); j.update_end()
    if j.txn_commit() != OK or f.failed is None:
        return ["the forced case didn't set up"]
    f.settle()
    first, second = lay.log[0], lay.log[1]
    if f.failed[0] // lay.S != second:
        return ["the failed record isn't in the second log sector"]
    header = f.read(second * lay.S, lay.rup(16))         # the first log sector takes the second's number
    f.mem[first * lay.S:first * lay.S + len(header)] = header
    f.restart()
    j = journal_class(f, lay)
    got = j.read(0, 0, 12)
    want = b"DUPE" + bytes(4) + b"MORE"
    return [] if got == want else [f"reads {got.hex()}, not {want.hex()}"]

LAYOUTS_BY_ID = {}
SEGMENT_TYPE = 0x5E
SCRIPTS = (("old", "new"), ("new", "old"), ("random", "new"))
DRIFT = True
TRACE = False

# ------------------------------------------------------------------ the bench
def bench(lay, seeds, count, journal_class=Journal, stop_early=False, quiet=False, part=(1, 1)):
    """Every check on one layout, or the runs of one part (I, N) of it; returns (runs, failures, first failure)."""
    runs = failures = turn = 0
    first = None
    def attempt(desc, **kw):
        nonlocal runs, failures, first, turn
        turn += 1
        if (turn - part[0]) % part[1]: return               # another part's
        runs += 1
        try:
            run(lay, ops, seed, journal_class=journal_class, **kw)
        except Fatal as e:
            if len(kw.get("fail_at", ())) >= 2: return     # two failures may stop the device, as designed
            failures += 1
            msg = f"seed {seed}, {desc}: Fatal: {e}"
            first = first or msg
            if failures <= 6 and not quiet: print("   ", msg)
        except Exception as e:
            failures += 1
            msg = f"seed {seed}, {desc}: {type(e).__name__}: {e}"
            first = first or msg
            if failures <= 6 and not quiet: print("   ", msg)
    for seed in range(seeds):
        ops = gen_ops(random.Random(seed), lay, count)
        rng = random.Random(seed + 1000)
        try:
            total = run(lay, ops, seed, journal_class=journal_class)
        except Exception as e:
            failures += 1; first = first or f"seed {seed}, no cut: {type(e).__name__}: {e}"; continue
        for cut in range(1, total + 1):
            attempt(f"cut at {cut}", cut_at=cut, recovery_cuts=3 if cut % 7 == 0 else 1 if cut % 3 == 0 else 0)
            if lay.kind == OVERWRITE:                    # lines that read one way at the next start, another later
                for script in SCRIPTS:
                    attempt(f"cut at {cut}, lines {script[0]} then {script[1]}", cut_at=cut, script=script)
            if stop_early and failures: return runs, failures, first
        for bad in range(1, total + 1):
            attempt(f"read-back failure at {bad}", fail_at=(bad,))
            if bad % 2 == 0:
                second = bad + rng.randint(1, 6)
                attempt(f"read-back failures at {bad} and {second}", fail_at=(bad, second))
            if bad % 3 == 0:
                attempt(f"read-back failure at {bad}, cut later", fail_at=(bad,), cut_at=bad + rng.randint(1, 30))
            if stop_early and failures: return runs, failures, first
        if part[0] != 1: continue
        for problem in fail_closed(lay, ops, journal_class):
            failures += 1; runs += 1; first = first or f"seed {seed}, failing closed: {problem}"
    return runs, failures, first

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seeds", type=int, default=2)
    ap.add_argument("--ops", type=int, default=20)
    ap.add_argument("--journal", choices=("model", "c"), default="model")
    ap.add_argument("--part", default="1/1", help="I/N: every N-th run, starting with the I-th")
    ap.add_argument("--trace", action="store_true", help="show a hash of every flash operation of each layout")
    ap.add_argument("root", nargs="?", help="the repository root, as run_checks passes it")
    args = ap.parse_args()
    if args.trace:
        global TRACE
        TRACE = True
    try: part = tuple(int(x) for x in args.part.split("/"))
    except ValueError: part = ()
    if len(part) != 2 or not 1 <= part[0] <= part[1]: ap.error("--part takes I/N, with I from 1 to N")
    journal_class = Journal
    if args.journal == "c":
        from cardlang.journal.cjournal import CJournal
        journal_class = CJournal
    ok = True
    for name, cfg in LAYOUTS.items():
        lay = Layout(**cfg)
        LAYOUTS_BY_ID[id(lay)] = cfg
        Traced.trace, Traced.operations = hashlib.sha256(), 0
        runs, failures, first = bench(lay, args.seeds, args.ops, journal_class=journal_class, part=part)
        good = failures == 0
        ok &= good
        trace = f", {Traced.operations} flash operations, {Traced.trace.hexdigest()[:24]}" if args.trace else ""
        print(("PASS " if good else "FAIL ") + f"{name}: {runs} runs{trace}" + ("" if good else f", {failures} failed; first: {first}"))
    if part[0] == 1:
        forced = [next(cfg for cfg in LAYOUTS.values() if cfg.get("kind", "erase") == kind) for kind in ("erase", OVERWRITE)]
        for cfg in forced:
            problems = same_numbers(Layout(**cfg), journal_class)
            ok &= not problems
            what = f"forced: an original in one of two log sectors with the same number, {Layout(**cfg).kind} memory"
            print(("PASS " if not problems else "FAIL ") + what + ("" if not problems else f": {problems[0]}"))
    print("ALL PASS" if ok else "FAILURES")
    return ok

if __name__ == "__main__":
    sys.exit(0 if main() else 1)
