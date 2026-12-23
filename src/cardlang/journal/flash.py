"""Simulated memory for the storage journal (ports/journal/README.md, JNL-1 to JNL-3, JNL-31): NOR flash, and overwrite memory.

It keeps its contents in memory, enforces the journal's rules about the flash, and can cut the power at any program or
erase, leaving the worst JNL-3 allows. Bits only move towards the erase value (JNL-3):
- a cut program leaves each of its units old, new, partly written, or written but losing bits by a later start;
- a cut erase leaves each unit between its old content and erased, possibly losing more bits later, and never reliably
  erased, so a program into it before a full erase is an error;
- a program can also be made to fail its read-back without a cut: some of its bits don't take, and may be lost further.

Starts are counted by `restart()`, and units that lose bits do so only at a start, as cells that leak charge while the
device is off. `drift=False` lets bits move both ways, which no real flash does; it's kept only to show why the journal
relies on JNL-3's physics.
"""
import random

class PowerCut(Exception):
    """The power went during a program or an erase. Everything in RAM is lost."""

class FlashRuleBroken(AssertionError):
    """The journal broke a rule of the flash: it programmed a unit twice, or into a sector whose erase was cut (JNL-2)."""

class Flash:
    def __init__(self, sector_size, sector_count, unit, erase_value=0xFF, seed=0, drift=True):
        assert sector_size % unit == 0
        self.sector_size, self.sector_count, self.unit, self.erase_value = sector_size, sector_count, unit, erase_value
        self.size = sector_size * sector_count
        self.mem = bytearray([erase_value]) * self.size
        self.used = bytearray(self.size // unit)    # 1: programmed, or touched by a cut erase, since the last full erase
        self.unstable = {}                           # unit -> (bytes read from start `at` on, at)
        self.rng = random.Random(seed)
        self.start = 0
        self.ops = 0                                 # programs and erases so far
        self.cut_at = None                           # the operation, counted from 1, that the power cuts
        self.fail_at = set()                         # operations whose program reads back wrong, with no cut
        self.drift = drift                           # True: bits only ever drift towards the erased value

    # ---- reading
    def _unit(self, u):
        if u in self.unstable:
            later, at = self.unstable[u]
            if self.start >= at:
                return later
        a = u * self.unit
        return bytes(self.mem[a:a + self.unit])

    def read(self, addr, n):
        assert 0 <= addr and addr + n <= self.size, (addr, n)
        if n == 0:
            return b""
        u0, u1 = addr // self.unit, (addr + n - 1) // self.unit
        data = b"".join(self._unit(u) for u in range(u0, u1 + 1))
        o = addr - u0 * self.unit
        return data[o:o + n]

    def restart(self):
        """The device starts again: unstable units may now read their other way."""
        self.start += 1

    # ---- writing
    def _tick(self):
        self.ops += 1
        return self.cut_at is not None and self.ops == self.cut_at

    def _garbage(self, n):
        return bytes(self.rng.getrandbits(8) for _ in range(n))

    def _set(self, u, data):
        a = u * self.unit
        self.mem[a:a + self.unit] = data
        self.unstable.pop(u, None)

    def _later(self):
        return self.start + 1 + self.rng.randrange(3)

    # ---- the physical model: a bit only ever moves towards the erased value, never away from it
    def _toward_erased(self, data, keep):
        """`data` with some of its programmed bits (those differing from the erase value) lost."""
        E = self.erase_value
        out = bytearray()
        for b in data:
            d = b ^ E                                    # the programmed bits
            mask = sum(1 << k for k in range(8) if self.rng.random() < keep)
            out.append((d & mask) ^ E)
        return bytes(out)

    def _program_drift(self, units, data, cut, failing):
        U = self.unit
        erased = bytes([self.erase_value]) * U
        for i, u in enumerate(units):
            new = data[i * U:(i + 1) * U]
            self.used[u] = 1
            if cut:
                mode = self.rng.choice(("old", "new", "new", "partial", "weak", "weak"))
                if mode == "new": self._set(u, new)
                elif mode == "partial": self._set(u, self._toward_erased(new, 0.6))
                elif mode == "weak":                     # right now, losing bits by a later start
                    self._set(u, new); self.unstable[u] = (self._toward_erased(new, 0.6), self._later())
                else: self._set(u, erased)
            elif failing and (i == 0 or self.rng.random() < 0.3):
                now = self._toward_erased(new, 0.5)
                if now == new: now = erased if new != erased else new
                self._set(u, now)
                if self.rng.random() < 0.5: self.unstable[u] = (self._toward_erased(now, 0.6), self._later())
            else:
                self._set(u, new)

    def program(self, addr, data):
        U = self.unit
        assert addr % U == 0 and len(data) % U == 0 and len(data) > 0, (addr, len(data))
        units = range(addr // U, (addr + len(data)) // U)
        for u in units:
            if self.used[u]:
                raise FlashRuleBroken(f"unit {u} programmed twice, or after a cut erase, without an erase between")
        cut = self._tick()
        failing = self.ops in self.fail_at
        if self.drift:
            self._program_drift(units, data, cut, failing)
            if cut: raise PowerCut()
            return
        for i, u in enumerate(units):
            new = data[i * U:(i + 1) * U]
            self.used[u] = 1
            if cut:
                mode = self.rng.choice(("old", "new", "new", "garbage", "unstable", "unstable"))
                old = bytes([self.erase_value]) * U
                if mode == "new": self._set(u, new)
                elif mode == "garbage": self._set(u, self._garbage(U))
                elif mode == "unstable":
                    now, later = (new, self._garbage(U)) if self.rng.random() < 0.7 else (old, new)
                    self._set(u, now); self.unstable[u] = (later, self._later())
            else:
                self._set(u, new)
        if failing and not cut:                      # some units don't take, and read wrong now
            mode = self.rng.choice(("garbage", "settles", "erased", "erased settles", "flips"))
            for i, u in enumerate(units):
                if i and self.rng.random() < 0.7:
                    continue                             # the first unit always fails, so the read-back sees it
                new = data[i * U:(i + 1) * U]
                erased = bytes([self.erase_value]) * U
                if mode == "garbage":                    # wrong, and stays wrong
                    self._set(u, self._garbage(U))
                elif mode == "settles":                  # wrong now, right from a later start on
                    self._set(u, self._garbage(U)); self.unstable[u] = (new, self._later())
                elif mode == "erased":                   # reads as never programmed, and stays so
                    self._set(u, erased)
                elif mode == "erased settles":           # reads as never programmed now, right later
                    self._set(u, erased); self.unstable[u] = (new, self._later())
                else:                                    # wrong now, wrong another way later
                    self._set(u, self._garbage(U)); self.unstable[u] = (self._garbage(U), self._later())
        if cut:
            raise PowerCut()

    def wipe(self, sector):
        """Erase a sector for a test that destroys data, outside the journal's rules."""
        self.erase(sector)

    def erase(self, sector):
        assert 0 <= sector < self.sector_count
        U, S = self.unit, self.sector_size
        units = range(sector * S // U, (sector + 1) * S // U)
        if self._tick() and self.drift:
            mode = self.rng.choice(("untouched", "erased", "partial", "weak"))
            for u in units:
                self.used[u] = 1
                old = self._unit(u)
                if mode == "erased": self._set(u, bytes([self.erase_value]) * U)
                elif mode == "partial": self._set(u, self._toward_erased(old, 0.5))
                elif mode == "weak":
                    now = self._toward_erased(old, 0.7)
                    self._set(u, now); self.unstable[u] = (self._toward_erased(now, 0.5), self._later())
            raise PowerCut()
        if self.ops == self.cut_at and not self.drift:
            mode = self.rng.choice(("untouched", "erased", "garbage", "unstable"))
            for u in units:
                self.used[u] = 1
                erased = bytes([self.erase_value]) * U
                if mode == "erased": self._set(u, erased)
                elif mode == "garbage" and self.rng.random() < 0.5: self._set(u, self._garbage(U))
                elif mode == "unstable":
                    self._set(u, erased); self.unstable[u] = (self._garbage(U), self._later())
            raise PowerCut()
        for u in units:
            self._set(u, bytes([self.erase_value]) * U)
            self.used[u] = 0

class OverwriteMemory(Flash):
    """A simulated RRAM or MRAM for the journal on overwrite memory (ports/journal/README.md JNL-1, JNL-31).

    It has no erase: any line can be written at any time, with any value, and a write always covers whole lines. Its
    power cuts are as bad as JNL-31 allows, with no physics to lean on:
    - a cut write leaves each line it covers old, new or random, and some of them change at later starts, from any of
      those to any other, and sometimes back again;
    - a write can also fail its read-back without a cut: its first line, and maybe others, read old or random now, and
      may change at later starts, to the right value or to another wrong one;
    - lines a write doesn't cover never change.

    `script`, a pair such as ("old", "new"), makes a cut deterministic instead: every line the cut write covers reads
    the first ("old", "new" or "random") at the next start, and the second from the start after that on.
    """

    def __init__(self, sector_size, sector_count, unit, seed=0, script=None):
        super().__init__(sector_size, sector_count, unit, 0xFF, seed=seed)
        self.script = script

    def _unit(self, u):
        a = u * self.unit
        value = bytes(self.mem[a:a + self.unit])
        for at, later in self.unstable.get(u, ()):
            if self.start >= at:
                value = later
        return value

    def _schedule(self, choices):
        """One to three changes at later starts, each to one of `choices`."""
        at, out = self.start, []
        for _ in range(1 + self.rng.randrange(3)):
            at += 1 + self.rng.randrange(3)
            out.append((at, self.rng.choice(choices)))
        return out

    def program(self, addr, data):
        U = self.unit
        assert addr % U == 0 and len(data) % U == 0 and len(data) > 0, (addr, len(data))
        units = range(addr // U, (addr + len(data)) // U)
        cut = self._tick()
        failing = self.ops in self.fail_at and not cut
        for i, u in enumerate(units):
            new, old = bytes(data[i * U:(i + 1) * U]), self._unit(u)
            if cut and self.script:
                v = {"old": old, "new": new, "random": self._garbage(U)}
                self._set(u, v[self.script[0]])
                self.unstable[u] = [(self.start + 2, v[self.script[1]])]
            elif cut:
                mode = self.rng.choice(("old", "new", "new", "random", "unstable", "unstable"))
                if mode == "old":
                    self._set(u, old)
                elif mode == "new":
                    self._set(u, new)
                elif mode == "random":
                    self._set(u, self._garbage(U))
                else:
                    self._set(u, self.rng.choice((old, new, self._garbage(U))))
                    self.unstable[u] = self._schedule((old, new, self._garbage(U)))
            elif failing and (i == 0 or self.rng.random() < 0.3):   # the first line always fails, so it's seen
                now = self.rng.choice((old, self._garbage(U)))
                if now == new:
                    now = bytes(b ^ 0x01 for b in new)
                self._set(u, now)
                if self.rng.random() < 0.6:
                    self.unstable[u] = self._schedule((new, self._garbage(U)))
            else:
                self._set(u, new)
        if cut:
            raise PowerCut()

    def erase(self, sector):
        raise FlashRuleBroken("overwrite memory has no erase (JNL-1)")

    def wipe(self, sector):
        """Overwrite a sector with random bytes, for a test that destroys data."""
        U, S = self.unit, self.sector_size
        for u in range(sector * S // U, (sector + 1) * S // U):
            self._set(u, self._garbage(U))
