"""Mutation testing of the journal's checker (tests/journal_check.py).

Each mutant puts back into the journal's model (src/cardlang/journal/journal.py) one flaw that a review of the design
found, or that the checker itself found, by replacing exact text in a copy of the source. One is left out: erasing a
page copy that failed its read-back, which under the physical flash model (bits only drift towards erased) can never be
taken for the page, so leaving it isn't a flaw. The checker then runs against
the mutant until it fails. A mutant the checker doesn't catch shows a gap in the checker.

Usage: uv run python -I tests/journal_mutants.py [--seeds N] [--ops N] [--only NAME]
"""
import sys, types, argparse, pathlib, random
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import journal_check as jc
from cardlang.journal import journal as J

SOURCE = pathlib.Path(J.__file__).read_text(encoding="utf-8")

MUTANTS = [
    ("one confirmation: the first is trusted, other copies are kept",
     [('            cands = second or first\n', '            cands = first\n'),
      ('        for s in others:                                 # before the log is touched, so no start can go back to them\n            self._erase(s)',
       '        for s in ():\n            self._erase(s)')]),
    ("no seal after recovery's copy",
     [('                    self._write(self._seal_rec(tag), tag)      # proves the copy complete at the next start\n', '')]),
    ("copies of one commit pile up",
     [('                if r["orig"] in newest:', '                if False:'),
      ('                if "orig" in last:', '                if False:')]),
    ("covered entries dropped within one commit",
     [('            if e["state"] == "committed" and e["tag"] != tag and any(', '            if e["state"] == "committed" and any(')]),
    ("a checkpoint at a start folds the last commit too",
     [('                    self.checkpoint(exclude=tag)', '                    self.checkpoint()')]),
    ("a sector stays open after a failed read-back",
     [('        self.cur = None                                  # closed: nothing may follow a record that may read wrong',
       '        pass')]),
    ("a retry pairs with any equal record before it",
     [('            named = where.get(nxt["orig"])',
       '            named = next((x for x in reversed(recs[:i]) if x["raw"] == nxt["raw"]), None)')]),
    ("the last commit isn't copied at a start",
     [('            if not follows:', '            if False:')]),
    ("spares found at a start are trusted as erased",
     [('        self.erased_self = set()\n        for s in others:', '        self.erased_self = set(lay.base)\n        for s in others:')]),
    ("the open transaction's records aren't live",
     [('        if self.txn: live.add(self.txn["tag"])\n', '')]),
    ("no sector kept for a retry",
     [('        if self._free_count() >= self.lay.reserve and', '        if self._free_count() >= self.lay.reserve - 1 and')]),
    ("sequence numbers come from commits only",
     [('            tags.append(r["tag"])\n', '            if r["kind"] == "commit" or r.get("flags", 0) & 1: tags.append(r["tag"])\n')]),
    ("recovery appends to the newest sector it found",
     [('        # step 6: a fresh sector\n        if not self._open():',
       '        # step 6: a fresh sector\n        _own = [r for r in recs if r["sector"] == order[-1]]\n'
       '        self.cur, self.pos = order[-1], (_own[-1]["end"] if _own else lay.log_hdr)\n        if False:')]),
    ("an aborted update in a transaction writes no cancel",
     [('        if self.txn is not None and u["flushed"] and not self.txn["failed"]:', '        if False:')]),
    ("a failed header's sector is never tried again",
     [('        for i in range(1, 2 * len(log) + 1):', '        for i in range(1, len(log) + 1):')]),
    ("recovery doesn't release a failed copy's sector",
     [('                        self.tag_sectors[tag].discard(fresh)   # only this attempt is there, and nothing relied on it\n', '')]),
]

def mutant_class(edits):
    src = SOURCE
    for old, new in edits:
        if src.count(old) != 1:
            raise SystemExit(f"mutant text not found exactly once: {old[:70]!r}")
        src = src.replace(old, new)
    mod = types.ModuleType("journal_mutant")
    mod.__file__ = J.__file__
    exec(compile(src, J.__file__, "exec"), mod.__dict__)
    mod.Fatal = J.Fatal                                  # so the checker recognises CL_FATAL from the mutant
    return mod.Journal

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seeds", type=int, default=3)
    ap.add_argument("--ops", type=int, default=20)
    ap.add_argument("--only")
    ap.add_argument("root", nargs="?", help="the repository root, as run_checks passes it")
    args = ap.parse_args()
    layouts = []
    for name, cfg in jc.LAYOUTS.items():
        lay = J.Layout(**cfg)
        jc.LAYOUTS_BY_ID[id(lay)] = cfg
        layouts.append((name, lay))
    survivors = 0
    for name, edits in MUTANTS:
        if args.only and args.only not in name:
            continue
        cls = mutant_class(edits)
        caught = None
        for lname, lay in layouts:
            runs, failures, first = jc.bench(lay, args.seeds, args.ops, journal_class=cls, stop_early=True, quiet=True)
            if failures:
                caught = f"{lname}, after {runs} runs: {first}"
                break
        if caught:
            print(f"CAUGHT   {name}\n         {caught[:200]}")
        else:
            survivors += 1
            print(f"SURVIVED {name}")
    print("ALL CAUGHT" if not survivors else f"{survivors} SURVIVED")
    return survivors == 0

if __name__ == "__main__":
    sys.exit(0 if main() else 1)
