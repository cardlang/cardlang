"""The storage journal of ports/journal/README.md, in Python.

This is the working model of the design, as the Python VM is of the C VM: small, slow, and written to follow the
document rule by rule, so that tests/journal_check.py can cut the power at every flash operation and check the result.
The C module (ports/journal/) is to do the same, and pass the same checks.

Sizes are the layout's (JNL-28, JNL-29). Statuses are strings: OK, TXN_CAPACITY, COMMIT_FAILED. `Fatal` is CL_FATAL.

The memory is of either kind (JNL-1): erase memory, flash, or overwrite memory, such as RRAM and MRAM, which is never
erased (JNL-31 to JNL-33).
"""
import struct, zlib
from collections import defaultdict

OK, TXN_CAPACITY, COMMIT_FAILED = "ok", "txn_capacity", "commit_failed"

class Fatal(Exception):
    """CL_FATAL: the journal can't go on (JNL-10, JNL-19, JNL-22, JNL-24)."""

T_SEG, T_COMMIT, T_CANCEL, T_RETRY, T_SEAL, T_STOP = 0x5E, 0xC0, 0xCA, 0xA9, 0x5A, 0xE0
ERASE, OVERWRITE = "erase", "overwrite"
NONE32 = 0xFFFFFFFF

def crc(b):
    return zlib.crc32(b) & 0xFFFFFFFF

def tie(rec, hc):
    """A record with its CRC field XORed with a log header's CRC: tied to that sector, or untied again (JNL-9)."""
    at = 16 if rec[0] == T_SEG else 12
    (c,) = struct.unpack_from("<I", rec, at)
    out = bytearray(rec)
    struct.pack_into("<I", out, at, c ^ hc)
    return bytes(out)

def ceil_div(a, b):
    return -(-a // b)

class Layout:
    """A build's choices (JNL-28) and what follows from them (JNL-29)."""
    def __init__(self, partitions, sector_size, unit, log_sectors, spares, staging, index_entries, allowance,
                 capacity=None, erase_value=0xFF, kind=ERASE):
        self.parts = list(partitions)
        assert kind in (ERASE, OVERWRITE)
        self.kind = kind
        self.S, self.U, self.E = sector_size, unit, erase_value if kind == ERASE else 0xFF
        self.L, self.k, self.Z, self.N, self.A = log_sectors, spares, staging, index_entries, allowance
        assert self.L >= 4 and self.k >= 1 and 1 <= self.Z <= 65535 and self.A <= min(self.N, 65535)
        assert self.S <= 65536 and self.S % self.U == 0
        self.page_hdr, self.log_hdr = self.rup(32), self.rup(16)
        self.conf = self.rup(4)                     # each of the two confirmations (JNL-7)
        self.page_size = self.S - self.page_hdr - 2 * self.conf
        self.part_base = [sum(self.parts[:i]) for i in range(len(self.parts))]
        self.P = max(1, ceil_div(sum(self.parts), self.page_size))
        self.base = list(range(0, self.P + self.k))
        self.log = list(range(self.P + self.k, self.P + self.k + self.L))
        self.sectors = self.P + self.k + self.L
        self.R = self.rup(20 + self.Z)
        self.log_payload = self.S - self.log_hdr
        assert self.log_payload >= self.R + self.rup(16), "a log sector must hold a retry record and a largest record"
        self.u = self.log_payload - self.R
        assert self.u > 0
        # a transaction fills the rest of the current sector, ceil(T/u) more and one for a retry; recovery's copy of
        # its commit needs one more (JNL-14)
        self.T = (self.L - 3) * self.u if capacity is None else capacity
        assert 0 < self.T <= (self.L - 3) * self.u
        self.reserve = ceil_div(self.T, self.u) + 1
        self.atomic = self._atomic()
        self.id = crc(struct.pack("<IIIIIIII", kind == OVERWRITE, self.S, self.U, self.E, self.L, self.k, self.Z, len(self.parts))
                      + b"".join(struct.pack("<I", p) for p in self.parts))

    def rup(self, n):
        return ceil_div(n, self.U) * self.U

    def _atomic(self):
        """The largest update, written in order, whose segments and commit fit in T and A (JNL-14)."""
        best = 0
        for segs in range(1, self.A + 1):
            full = (segs - 1) * self.rup(20 + self.Z)
            for last in (self.Z,):
                size = full + self.rup(20 + last) + (self.rup(16) if segs > 1 else 0)
                if size <= self.T:
                    best = (segs - 1) * self.Z + last
        return best

class Journal:
    def __init__(self, flash, layout):
        self.f, self.lay = flash, layout
        self.ow = layout.kind == OVERWRITE
        assert flash.sector_size == layout.S and flash.unit == layout.U and flash.sector_count == layout.sectors
        self.pages = {}            # page -> [sector, version, applied]
        self.spares = set()
        self.erased_self = set()   # base sectors this run erased itself (JNL-19 step 2.1)
        self.last_written = None
        self.log_lsn = {}          # log sector -> log sector number, for valid headers
        self.log_hc = {}           # log sector -> its header's CRC, which its records are tied to (JNL-9)
        self.cur, self.pos, self.last_opened = None, 0, layout.log[-1]
        self.next_lsn, self.next_seq = 1, 1
        self.tag_sectors = defaultdict(set)
        self.index = []
        self.txn = None
        self.upd = None
        self._recover()

    # ------------------------------------------------------------------ addresses and formats (JNL-7 to JNL-9)
    def _addr(self, sector, off=0):
        return sector * self.lay.S + off

    def _pad(self, b):
        return b + bytes([self.lay.E]) * (self.lay.rup(len(b)) - len(b))

    def _log_header(self, lsn):
        h = struct.pack("<4sII", b"CLJL", self.lay.id, lsn)
        return self._pad(h + struct.pack("<I", crc(h)))

    def _page_header(self, page, version, applied, dcrc):
        h = struct.pack("<4sIIIIII", b"CLJP", self.lay.id, page, version, applied, dcrc, NONE32)
        hc = crc(h)
        return self._pad(h + struct.pack("<I", hc)), hc

    def _confirmation(self, hc):
        return self._pad(struct.pack("<I", hc))

    def _segment(self, flags, part, tag, off, data, upd):
        h = struct.pack("<BBHIIHH", T_SEG, flags, part, tag, off, len(data), upd)
        c = crc(h + data)
        return self._pad(h + struct.pack("<I", c) + data), c

    def _stop_rec(self):
        return self._small(T_STOP, 0xFFFF, NONE32, NONE32)

    def _small(self, typ, a, b, c):
        h = struct.pack("<BBHII", typ, 0xFF, a, b, c)
        return self._pad(h + struct.pack("<I", crc(h)))

    def _commit_rec(self, count, seq, rcrc):
        return self._small(T_COMMIT, count, seq, rcrc)

    def _cancel_rec(self, upd, tag):
        return self._small(T_CANCEL, upd, tag, NONE32)

    def _retry_rec(self, off, lsn):
        return self._small(T_RETRY, off, lsn, NONE32)

    def _seal_rec(self, tag):
        return self._small(T_SEAL, 0xFFFF, tag, NONE32)

    # ------------------------------------------------------------------ pages and the page table (JNL-17)
    def _pages_of(self, part, off, n):
        a = self.lay.part_base[part] + off
        ps = self.lay.page_size
        return range(a // ps, (a + n - 1) // ps + 1) if n else range(0)

    def _page_bytes(self, p):
        return bytearray(self.f.read(self._addr(self.pages[p][0], self.lay.page_hdr), self.lay.page_size))

    def _forget(self, s):
        """Sector s no longer holds what it held: its records, and its log header."""
        for secs in self.tag_sectors.values():
            secs.discard(s)
        self.log_lsn.pop(s, None)
        self.log_hc.pop(s, None)

    def _erase(self, s):
        assert not self.ow
        self.f.erase(s)
        self._forget(s)
        if s in self.lay.base:
            self.erased_self.add(s)

    def _settle(self, addr, data):
        """A write on overwrite memory that must take: read back, made once more, or CL_FATAL (JNL-33)."""
        for attempt in range(2):
            self.f.program(addr, data)
            if self.f.read(addr, len(data)) == data:
                return
        raise Fatal("the memory is failing")

    def _retire(self, s):
        """JNL-32: zeros over a base sector's confirmations and page header, or over a log sector's header."""
        lay = self.lay
        self._forget(s)
        if s in lay.base:
            for at, n in ((lay.S - 2 * lay.conf, lay.conf), (lay.S - lay.conf, lay.conf), (0, lay.page_hdr)):
                self._settle(self._addr(s, at), bytes(n))
        else:
            self._settle(self._addr(s), bytes(lay.log_hdr))

    # ------------------------------------------------------------------ liveness and free sectors (JNL-8)
    def _live_tags(self, exclude=()):
        live = set(exclude)
        if self.txn: live.add(self.txn["tag"])
        if self.upd: live.add(self.upd["tag"])
        for e in self.index:
            if e["state"] != "committed" or any(self.pages[p][2] < e["tag"] for p in self._pages_of(e["part"], e["off"], e["n"])):
                live.add(e["tag"])
        return live

    def _free(self, s, live=None):
        if s == self.cur:
            return False
        live = self._live_tags() if live is None else live
        return not any(s in self.tag_sectors[t] for t in live)

    def _free_count(self):
        live = self._live_tags()
        return sum(1 for s in self.lay.log if self._free(s, live))

    # ------------------------------------------------------------------ appending (JNL-10)
    def _open(self):
        """Open the next free log sector after the current one. False if none is free."""
        log = self.lay.log
        start = log.index(self.cur if self.cur is not None else self.last_opened)
        old, self.cur = self.cur, None
        live = self._live_tags()
        for i in range(1, 2 * len(log) + 1):           # a second pass tries again a sector whose header failed
            s = log[(start + i) % len(log)]
            if s == old or not self._free(s, live):
                continue
            if self.ow: self._forget(s)                  # the new header is written over the old one
            else: self._erase(s)
            lsn, self.next_lsn = self.next_lsn, self.next_lsn + 1
            hdr = self._log_header(lsn)
            self.f.program(self._addr(s), hdr)
            if self.f.read(self._addr(s), len(hdr)) != hdr:
                continue                                 # dirty, its number used up
            self.log_lsn[s], self.log_hc[s] = lsn, crc(hdr[:12])
            self.cur, self.pos, self.last_opened = s, self.lay.log_hdr, s
            return True
        return False

    def _write(self, rec, tag, room=0):
        """Program one record, untied, tied to its sector (JNL-9), at the end of the current sector, opening one if needed. Returns ("ok", sector, off),
        ("bad", sector, off) when it doesn't read back (the sector is then closed), or None if no sector is free."""
        if self.cur is None or self.pos + len(rec) + room > self.lay.S:
            if not self._open():
                return None
        s, o = self.cur, self.pos
        self.pos += len(rec)
        self.tag_sectors[tag].add(s)
        rec = tie(rec, self.log_hc[s])
        self.f.program(self._addr(s, o), rec)
        if self.f.read(self._addr(s, o), len(rec)) == rec:
            return ("ok", s, o)
        self.cur = None                                  # closed: nothing may follow a record that may read wrong
        return ("bad", s, o)

    def _append(self, rec, tag):
        """Write a record, and again behind a retry record if it doesn't read back. Returns where the copy that counts
        starts, or None if the flash is failing (JNL-10)."""
        r = self._write(rec, tag)
        if r is None:
            return None
        if r[0] == "ok":
            return r[1], r[2]
        _, s, o = r
        retry = self._retry_rec(o, self.log_lsn[s])
        r1 = self._write(retry, tag, room=len(rec))
        if r1 is None or r1[0] != "ok":
            return None
        r2 = self._write(rec, tag)
        if r2 is None or r2[0] != "ok":
            return None
        return r2[1], r2[2]

    # ------------------------------------------------------------------ room (JNL-14)
    def _room(self):
        if self._free_count() >= self.lay.reserve and self.lay.N - len(self.index) >= self.lay.A:
            return
        self.checkpoint()
        assert self._free_count() >= self.lay.reserve and self.lay.N - len(self.index) >= self.lay.A, "no room after a checkpoint"

    # ------------------------------------------------------------------ updates and transactions (JNL-11 to JNL-13)
    def update_begin(self, part, off, n):
        assert self.upd is None
        if n > self.lay.atomic:
            return TXN_CAPACITY
        if self.txn is None:
            self._room()
            tag, self.next_seq = self.next_seq, self.next_seq + 1
            upd = 0
        else:
            tag, upd = self.txn["tag"], self.txn["upd"]
            self.txn["upd"] += 1
        self.upd = dict(part=part, off=off, n=n, tag=tag, upd=upd, alone=self.txn is None, buf=bytearray(), bstart=0,
                        flushed=[], bytes=0, segs=0, failed=False)
        return OK

    def update_write(self, off, data):
        u = self.upd
        assert u["off"] <= off and off + len(data) <= u["off"] + u["n"]
        for i, b in enumerate(data):
            p = off + i
            if u["buf"] and (p != u["bstart"] + len(u["buf"]) or len(u["buf"]) == self.lay.Z):
                st = self._flush(final=False)
                if st != OK:
                    return st
            if not u["buf"]:
                u["bstart"] = p
            u["buf"].append(b)
        return OK

    def _owner(self):
        return self.txn if self.txn is not None else self.upd

    def _flush(self, final):
        u, owner = self.upd, self._owner()
        if not u["buf"]:
            return OK
        data, bstart = bytes(u["buf"]), u["bstart"]
        u["buf"] = bytearray()
        if owner["failed"]:
            return OK                                    # a failed transaction writes nothing more (JNL-10)
        self_commit = u["alone"] and final and not u["flushed"]
        rec, c = self._segment(1 if self_commit else 0, u["part"], u["tag"], bstart, data, u["upd"])
        owner["bytes"] += len(rec)
        owner["segs"] += 1
        if owner["bytes"] > self.lay.T or owner["segs"] > self.lay.A or len(self.index) >= self.lay.N:
            return TXN_CAPACITY
        loc = self._append(rec, u["tag"])
        if loc is None:
            if self_commit:
                raise Fatal("a self-committing segment can't be written")
            owner["failed"] = True
            return OK
        e = dict(part=u["part"], off=bstart, n=len(data), addr=self._addr(loc[0], loc[1] + 20), tag=u["tag"],
                 upd=u["upd"], state="open", crc=c)
        self.index.append(e)
        u["flushed"].append(e)
        if self_commit:
            e["state"] = "committed"
            self._drop_covered(u["tag"], [e])
        return OK

    def update_end(self):
        u = self.upd
        st = self._flush(final=True)
        if st != OK:
            self.update_abort()
            return st
        self.upd = None
        if not u["alone"]:
            for e in u["flushed"]:
                e["state"] = "pending"
            self.txn["segs_list"].extend(u["flushed"])
            return OK
        if u["failed"]:
            for e in u["flushed"]:
                self.index.remove(e)
            return COMMIT_FAILED
        if not u["flushed"] or u["flushed"][0]["state"] == "committed":
            return OK                                    # empty, or one self-committing segment
        return self._commit(u["tag"], u["flushed"])

    def _commit(self, tag, segs):
        rcrc = crc(b"".join(struct.pack("<I", e["crc"]) for e in segs))
        if self._append(self._commit_rec(len(segs), tag, rcrc), tag) is None:
            raise Fatal("a commit record can't be written")
        for e in segs:
            e["state"] = "committed"
        self._drop_covered(tag, segs)
        return OK

    def update_abort(self):
        u, self.upd = self.upd, None
        for e in u["flushed"]:
            if e in self.index:
                self.index.remove(e)
        if self.txn is not None and u["flushed"] and not self.txn["failed"]:
            if self._append(self._cancel_rec(u["upd"], u["tag"]), u["tag"]) is None:
                self.txn["failed"] = True

    def txn_begin(self):
        assert self.txn is None and self.upd is None
        self._room()
        self.txn = dict(tag=self.next_seq, upd=0, segs_list=[], bytes=0, segs=0, failed=False)
        self.next_seq += 1

    def txn_commit(self):
        assert self.upd is None
        t, self.txn = self.txn, None
        if t["failed"]:
            for e in t["segs_list"]:
                if e in self.index:
                    self.index.remove(e)
            return COMMIT_FAILED
        if not t["segs_list"]:
            return OK
        return self._commit(t["tag"], t["segs_list"])

    def txn_abort(self):
        if self.upd is not None:
            self.update_abort()
        t, self.txn = self.txn, None
        for e in t["segs_list"]:
            if e in self.index:
                self.index.remove(e)

    def _drop_covered(self, tag, new):
        """JNL-17: entries of earlier commits lying wholly inside one segment of this commit."""
        keep = []
        for e in self.index:
            if e["state"] == "committed" and e["tag"] != tag and any(
                    n["part"] == e["part"] and n["off"] <= e["off"] and e["off"] + e["n"] <= n["off"] + n["n"] for n in new):
                continue
            keep.append(e)
        self.index = keep

    # ------------------------------------------------------------------ reading (JNL-18)
    def read(self, part, off, n):
        lay = self.lay
        out = bytearray(n)
        base = lay.part_base[part] + off
        ps = lay.page_size
        for i in range(n):
            la = base + i
            p = la // ps
            out[i] = self.f.read(self._addr(self.pages[p][0], lay.page_hdr + la % ps), 1)[0]
        for e in self.index:
            if e["state"] == "open" or e["part"] != part:
                continue
            lo, hi = max(off, e["off"]), min(off + n, e["off"] + e["n"])
            for q in range(lo, hi):
                p = (lay.part_base[part] + q) // ps
                if e["state"] == "committed" and e["tag"] <= self.pages[p][2]:
                    continue
                out[q - off] = self.f.read(e["addr"] + q - e["off"], 1)[0]
        return bytes(out)

    # ------------------------------------------------------------------ checkpoints (JNL-19)
    def _next_spare(self):
        b = self.lay.base
        start = b.index(self.last_written)
        for i in range(1, len(b) + 1):
            s = b[(start + i) % len(b)]
            if s in self.spares:
                return s
        raise Fatal("no spare")

    def _program_page(self, s, page, version, applied, content):
        lay = self.lay
        payload = bytes(content)
        ch = max(lay.U, 32 // lay.U * lay.U)
        for o in range(0, len(payload), ch):
            piece = payload[o:o + ch]
            self.f.program(self._addr(s, lay.page_hdr + o), self._pad(piece) if len(piece) % lay.U else piece)
        hdr, hc = self._page_header(page, version, applied, crc(payload))
        self.f.program(self._addr(s), hdr)
        if self.f.read(self._addr(s, lay.page_hdr), lay.page_size) != payload or self.f.read(self._addr(s), len(hdr)) != hdr:
            return False
        conf = self._confirmation(hc)
        for at in (lay.S - 2 * lay.conf, lay.S - lay.conf):        # the first confirmation, then the second
            self.f.program(self._addr(s, at), conf)
            if self.f.read(self._addr(s, at), lay.conf) != conf:
                return False
        return True

    def checkpoint(self, exclude=None):
        """Fold every commit, or every commit but `exclude`, into the pages."""
        assert self.txn is None and self.upd is None
        folded = [e for e in self.index if e["state"] == "committed" and e["tag"] != exclude]
        if not folded:
            return
        S = max(e["tag"] for e in folded)
        lay, ps = self.lay, self.lay.page_size
        pages = sorted({p for e in folded for p in self._pages_of(e["part"], e["off"], e["n"]) if e["tag"] > self.pages[p][2]})
        for p in pages:
            sec, ver, applied = self.pages[p]
            content = self._page_bytes(p)
            for e in folded:
                if e["tag"] <= applied:
                    continue
                la0 = lay.part_base[e["part"]] + e["off"]
                for j in range(e["n"]):
                    la = la0 + j
                    if la // ps == p:
                        content[la % ps] = self.f.read(e["addr"] + j, 1)[0]
            for attempt in range(2):
                s = self._next_spare()
                if not self.ow:                          # overwrite memory writes a spare as it is (JNL-32)
                    if s not in self.erased_self:
                        self._erase(s)
                    self.erased_self.discard(s)
                if self._program_page(s, p, ver + 1, S, content):
                    break
                if self.ow: self._retire(s)              # a failed copy stops counting before the next spare is tried
                else: self._erase(s)
                self.last_written = s                    # so the next try takes another spare
            else:
                raise Fatal("a page can't be written")
            self.pages[p] = [s, ver + 1, S]
            self.spares.discard(s)
            self.last_written = s
            if self.ow: self._retire(sec)                # the old copy stops counting (JNL-32)
            else: self._erase(sec)
            self.spares.add(sec)
        fold = set(map(id, folded))
        self.index = [e for e in self.index if id(e) not in fold]

    def idle(self):
        if self.txn is None and self.upd is None:
            if self._free_count() < (self.lay.L - 1) / 2 or len(self.index) > self.lay.N / 2:
                self.checkpoint()

    # ------------------------------------------------------------------ formatting (JNL-6)
    def _format(self):
        lay = self.lay
        for s in range(lay.sectors):
            if self.ow: self._retire(s)
            else: self.f.erase(s)
        self.pages, self.spares, self.erased_self = {}, set(lay.base[lay.P:]), set(lay.base[lay.P:])
        self.log_lsn, self.log_hc, self.tag_sectors, self.index = {}, {}, defaultdict(set), []
        zero = bytes(lay.page_size)
        for p in range(lay.P):
            if not self._program_page(p, p, 1, 0, zero):
                if self.ow: self._retire(p)
                else: self.f.erase(p)
                if not self._program_page(p, p, 1, 0, zero):
                    raise Fatal("formatting failed")
            self.pages[p] = [p, 1, 0]
        self.last_written = lay.P - 1
        self.cur, self.last_opened, self.next_lsn, self.next_seq = None, lay.log[-1], 1, 1
        if not self._open():
            raise Fatal("formatting failed")

    # ------------------------------------------------------------------ recovery (JNL-22)
    def _parse(self, s, lsn):
        """The records of log sector s, up to the first that isn't valid (JNL-9), and where they end: an offset, or
        None when the log ends at the sector's end or in a stop."""
        lay, out = self.lay, []
        hc = self.log_hc[s]
        off = lay.log_hdr
        end = None
        erased = bytes([lay.E]) * lay.U
        while off + lay.U <= lay.S:
            first = self.f.read(self._addr(s, off), lay.U)
            if first == erased:
                end = off
                break
            typ = first[0]
            if typ == T_SEG:
                if off + 20 > lay.S: end = off; break
                h = self.f.read(self._addr(s, off), 20)
                _, flags, part, tag, roff, n, upd = struct.unpack("<BBHIIHH", h[:16])
                size = lay.rup(20 + n)
                if n > lay.Z or off + size > lay.S or part >= len(lay.parts): end = off; break
                raw = tie(self.f.read(self._addr(s, off), size), hc)
                (c,) = struct.unpack("<I", raw[16:20])
                if crc(raw[:16] + raw[20:20 + n]) != c: end = off; break
                r = dict(kind="seg", flags=flags, part=part, tag=tag, off=roff, n=n, upd=upd, crc=c,
                         data_addr=self._addr(s, off + 20))
            elif typ in (T_COMMIT, T_CANCEL, T_RETRY, T_SEAL, T_STOP):
                size = lay.rup(16)
                if off + size > lay.S: end = off; break
                raw = tie(self.f.read(self._addr(s, off), size), hc)
                h = raw[:12]
                if crc(h) != struct.unpack("<I", raw[12:16])[0]: end = off; break
                if typ == T_STOP: break                  # recovery settled the end here (JNL-33)
                _, _, a, b, c = struct.unpack("<BBHII", h)
                if typ == T_COMMIT: r = dict(kind="commit", count=a, tag=b, rcrc=c)
                elif typ == T_CANCEL: r = dict(kind="cancel", upd=a, tag=b)
                elif typ == T_SEAL: r = dict(kind="seal", tag=b)
                else: r = dict(kind="retry", roff=a, rlsn=b)
            else:
                end = off
                break
            r.update(sector=s, lsn=lsn, at=off, end=off + size, raw=raw)   # raw is untied: the same in any sector
            out.append(r)
            off += size
        return out, end

    def _recover(self):
        lay, f = self.lay, self.f
        page_copies = []                                 # (sector, page, version, applied, confirmed)
        log_hdrs = {}
        any_valid = False
        for s in range(lay.sectors):
            raw = f.read(self._addr(s), 32)
            if raw[:4] == b"CLJP" and crc(raw[:28]) == struct.unpack("<I", raw[28:32])[0]:
                _, lid, page, ver, applied, dcrc, _ = struct.unpack("<4sIIIIII", raw[:28])
                if lid != lay.id: raise Fatal("a header for another layout")
                any_valid = True
                if s in lay.base and page < lay.P:
                    payload = f.read(self._addr(s, lay.page_hdr), lay.page_size)
                    want = self._confirmation(crc(raw[:28]))
                    ok = crc(payload) == dcrc
                    first = ok and f.read(self._addr(s, lay.S - 2 * lay.conf), lay.conf) == want
                    second = first and f.read(self._addr(s, lay.S - lay.conf), lay.conf) == want
                    page_copies.append((s, page, ver, applied, first, second))
            elif raw[:4] == b"CLJL" and crc(raw[:12]) == struct.unpack("<I", raw[12:16])[0]:
                _, lid, lsn = struct.unpack("<4sII", raw[:12])
                if lid != lay.id: raise Fatal("a header for another layout")
                any_valid = True
                if s in lay.log:
                    log_hdrs[s] = lsn
                    self.log_hc[s] = crc(raw[:12])
        # step 2
        if not any_valid:
            return self._format()
        if not log_hdrs:
            if all(v == 1 and a == 0 for (_, _, v, a, _, _) in page_copies):
                return self._format()
            raise Fatal("the log was lost")
        if self.ow:                                      # JNL-33 1: a header a cut left can't turn back into the old one
            last_found = max(log_hdrs, key=lambda s: log_hdrs[s])
            nxt = max(log_hdrs.values()) + 1
            for s in lay.log:
                if s not in log_hdrs:
                    hdr = self._log_header(nxt)
                    self._settle(self._addr(s), hdr)
                    log_hdrs[s], self.log_hc[s], nxt = nxt, crc(hdr[:12]), nxt + 1
        # step 3
        others = []
        for p in range(lay.P):
            first = [c for c in page_copies if c[1] == p and c[4]]
            second = [c for c in first if c[5]]
            cands = second or first
            if not cands: raise Fatal(f"page {p} has no confirmed copy")
            best = max(cands, key=lambda c: c[2])
            if sum(1 for c in cands if c[2] == best[2]) > 1: raise Fatal("two confirmed copies with the same version")
            self.pages[p] = [best[0], best[2], best[3]]
            others += [c[0] for c in first if c is not best]
            if self.ow:                                  # and those above the chosen one, confirmed or not (JNL-33 2)
                others += [c[0] for c in page_copies if c[1] == p and c[2] > best[2] and c[0] not in others]
        used = {v[0] for v in self.pages.values()}
        self.spares = {s for s in lay.base if s not in used}
        self.erased_self = set()
        for s in others:                                 # before the log is touched, so no start can go back to them
            if self.ow: self._retire(s)
            else: self._erase(s)
        self.last_written = max(self.pages.items(), key=lambda kv: (kv[1][2], kv[0]))[1][0]
        # step 4
        self.log_lsn = dict(log_hdrs)
        order = sorted(log_hdrs, key=lambda s: log_hdrs[s])
        recs = []
        for s in order:
            found, end = self._parse(s, log_hdrs[s])
            recs.extend(found)
            if self.ow and end is not None and end + lay.rup(16) <= lay.S:
                self._settle(self._addr(s, end), tie(self._stop_rec(), self.log_hc[s]))   # JNL-33 3
        where = {(r["lsn"], r["at"]): r for r in recs}
        prev = None
        for i, r in enumerate(recs):
            if r["kind"] == "seal" and prev is not None and prev["sector"] == r["sector"]:
                r["after"] = prev                        # the copy it seals
            prev = r
            if r["kind"] != "retry":
                continue
            nxt = recs[i + 1] if i + 1 < len(recs) else None
            if nxt is None or nxt["sector"] != r["sector"] or nxt["at"] != r["end"] or nxt["kind"] == "retry":
                continue
            r["tag"], r["copy"] = nxt["tag"], nxt
            nxt["orig"] = (r["rlsn"], r["roff"])         # a copy always names the original record
            named = where.get(nxt["orig"])
            if named is not None and named is not nxt and named["raw"] == nxt["raw"]:   # the same record (JNL-9)
                named["superseded"] = True
                nxt["orig_valid"] = True                 # the original still reads right, so it's an instance too
        # of several copies of one original, only the newest counts (JNL-22 step 4)
        newest = {}
        for r in recs:
            if "orig" in r:
                if r["orig"] in newest:
                    newest[r["orig"]]["superseded"] = True
                newest[r["orig"]] = r
        tags = [0]
        for r in recs:
            if "tag" not in r:
                continue
            tags.append(r["tag"])
            self.tag_sectors[r["tag"]].add(r["sector"])
        counted = [r for r in recs if r["kind"] not in ("retry", "seal") and not r.get("superseded")]
        cancels = {(r["tag"], r["upd"]) for r in counted if r["kind"] == "cancel"}
        closing, segs_of = {}, {}                        # tag -> its newest closing record, and its segments
        for i, r in enumerate(counted):
            if r["kind"] == "seg" and r["flags"] & 1:
                closing[r["tag"]], segs_of[r["tag"]] = r, [r]
            elif r["kind"] == "commit":
                segs = [x for x in counted[:i] if x["kind"] == "seg" and x["tag"] == r["tag"]
                        and (x["tag"], x["upd"]) not in cancels and not x["flags"] & 1]
                if len(segs) == r["count"] and crc(b"".join(struct.pack("<I", x["crc"]) for x in segs)) == r["rcrc"]:
                    closing[r["tag"]], segs_of[r["tag"]] = r, segs
        valid = sorted(closing, key=lambda tg: counted.index(closing[tg]))
        self.index = []
        for tag in valid:
            new = []
            for x in segs_of[tag]:
                e = dict(part=x["part"], off=x["off"], n=x["n"], addr=x["data_addr"], tag=tag, upd=x["upd"],
                         state="committed", crc=x["crc"])
                if all(self.pages[p][2] >= tag for p in self._pages_of(e["part"], e["off"], e["n"])):
                    continue
                new.append(e)
            self.index.extend(new)
            self._drop_covered(tag, new)
        self.next_seq = max(tags + [v[2] for v in self.pages.values()]) + 1
        self.next_lsn = max(log_hdrs.values()) + 1
        self.last_opened = last_found if self.ow else order[-1]
        self.cur = None
        # step 5: make the last commit safe
        if valid:
            tag = valid[-1]
            last = closing[tag]
            end = last["end"]
            if self.ow:                                  # a valid record, not a stop: old lines aren't erased here
                follows = any(r["sector"] == last["sector"] and r["at"] == end for r in recs)
            else:
                follows = end + lay.U <= lay.S and f.read(self._addr(last["sector"], end), lay.U) != bytes([lay.E]) * lay.U
            if not follows:
                raw = last["raw"]
                olsn, ooff = last.get("orig", (last["lsn"], last["at"]))
                if last.get("orig_valid"):               # copies made by earlier starts: the original still
                    for r in recs:                       # holds the change, so their sectors can be released
                        if r.get("orig") == last["orig"]:
                            self.tag_sectors[tag].discard(r["sector"])
                if self._free_count() == 0:
                    self.checkpoint(exclude=tag)
                retry = self._retry_rec(ooff, olsn)
                for attempt in range(lay.L + 1):
                    if not self._open():
                        raise Fatal("no free log sector at a start")
                    fresh = self.cur
                    r1 = self._write(retry, tag, room=len(raw))
                    r2 = r1 and r1[0] == "ok" and self._write(raw, tag, room=lay.rup(16))
                    if not (r2 and r2[0] == "ok"):
                        self.tag_sectors[tag].discard(fresh)   # only this attempt is there, and nothing relied on it
                        continue
                    self._write(self._seal_rec(tag), tag)      # proves the copy complete at the next start
                    if last["kind"] == "seg":
                        for e in self.index:
                            if e["tag"] == tag:
                                e["addr"] = self._addr(r2[1], r2[2] + 20)
                    break
                else:
                    raise Fatal("the last commit can't be copied")
                return
        # step 6: a fresh sector
        if not self._open():
            self.checkpoint()
            if not self._open():
                raise Fatal("no free log sector at a start")
