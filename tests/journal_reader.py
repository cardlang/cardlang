"""Reads a storage journal's region from its bytes, to check from the outside what the journal says about itself.

    python tests/journal_reader.py <file with a dump of the flash> [--memory overwrite]

It's written from the formats in ports/journal/README.md (JNL-7 to JNL-9) and shares no code with the journal or with
its model in src/cardlang/journal/. It only reads: it doesn't recover anything, so the dump has to be of a journal that
is open. The region is found by its headers, on the first sector boundary that has one.
"""
import argparse
import struct
import zlib
from dataclasses import dataclass, field
from pathlib import Path

PAGE_MAGIC, LOG_MAGIC = b"CLJP", b"CLJL"
PAGE_HEADER, LOG_HEADER, SEGMENT_HEADER, SMALL_RECORD, CONFIRMATION = 32, 16, 20, 16, 4
SEGMENT = 0x5E
SMALL_RECORDS = {0xC0: "commit", 0xCA: "cancel", 0xA9: "retry", 0x5A: "seal", 0xE0: "stop"}


@dataclass
class Record:
    kind: str                   # segment, committed segment, a value of SMALL_RECORDS, or broken
    position: int
    size: int = 0
    tag: int = 0
    partition: int = 0
    offset: int = 0
    number: int = 0             # of a commit its segments, of a cancel the update, of a retry record the log sector
    data: bytes = b""
    own_crc: int = 0
    crcs: int = 0               # of a commit: the CRC over its segments' own CRCs


@dataclass
class LogSector:
    number: int = 0             # 0 without a valid header
    records: list = field(default_factory=list)


@dataclass
class Page:
    page: int
    version: int
    applied: int
    content: bytes


class Region:
    """The region in a dump: `base`, a Page or None for each base sector, and `log`, a LogSector for each log sector."""

    def __init__(self, flash, log_sectors=8, sector_size=4096, unit=8, overwrite=False):
        self.sector_size, self.unit, self.overwrite = sector_size, unit, overwrite
        sectors = [flash[i:i + sector_size] for i in range(0, len(flash), sector_size)]
        headers = [i for i, s in enumerate(sectors) if s[:4] in (PAGE_MAGIC, LOG_MAGIC) and self._layout(s) is not None]
        if not headers:
            raise ValueError("the dump has no journal")
        layout = self._layout(sectors[headers[0]])
        assert {self._layout(sectors[i]) for i in headers} == {layout}, "headers of two layouts"
        # The first base sector may be a spare, and the first log sector always has a header: format opens it (JNL-6).
        self.first_log = next(i for i in headers if sectors[i][:4] == LOG_MAGIC)
        copies = [self._page(s) for s in sectors[:self.first_log]]
        first_page = next(i for i, c in enumerate(copies) if c is not None)
        pages = 1 + max(c.page for c in copies if c is not None)
        self.start = min(first_page, self.first_log - pages - 1)       # one spare
        self.base = copies[self.start:]
        for i, copy in enumerate(self.base):
            if copy and any(c and c.page == copy.page and c.version > copy.version for c in self.base):
                self.base[i] = None
        self.log = [self._log_sector(s) for s in sectors[self.first_log:self.first_log + log_sectors]]

    def _round(self, size):
        return -(-size // self.unit) * self.unit

    @staticmethod
    def _layout(sector):
        covered = {PAGE_MAGIC: 28, LOG_MAGIC: 12}[bytes(sector[:4])]
        crc, = struct.unpack_from("<I", sector, covered)
        return struct.unpack_from("<I", sector, 4)[0] if zlib.crc32(sector[:covered]) == crc else None

    def _page(self, sector):
        """The page whose copy the sector is, if the header, the content and both confirmations are valid (JNL-7)."""
        if sector[:4] != PAGE_MAGIC or self._layout(sector) is None:
            return None
        _, _, page, version, applied, data_crc, _, header_crc = struct.unpack("<4s7I", sector[:PAGE_HEADER])
        confirmation = self._round(CONFIRMATION)
        end = self.sector_size - 2 * confirmation
        content = sector[self._round(PAGE_HEADER):end]
        confirmed = all(struct.unpack_from("<I", sector, at)[0] == header_crc for at in (end, end + confirmation))
        return Page(page, version, applied, content) if zlib.crc32(content) == data_crc and confirmed else None

    def _log_sector(self, sector):
        if sector[:4] != LOG_MAGIC or self._layout(sector) is None:
            return LogSector()
        number, header_crc = struct.unpack_from("<2I", sector, 8)
        found, position = LogSector(number), self._round(LOG_HEADER)
        while position + self.unit <= self.sector_size:
            record = self._record(sector, position, header_crc)
            if record is None:
                blank = sector[position:position + self.unit] == b"\xff" * self.unit
                if not blank and not self.overwrite:
                    found.records.append(Record("broken", position))
                break
            found.records.append(record)
            if record.kind == "stop":
                break
            position += record.size
        return found

    def _record(self, sector, at, header_crc):
        """The valid record at a position, or None (JNL-9)."""
        if at + SMALL_RECORD > self.sector_size:
            return None
        if sector[at] == SEGMENT and at + SEGMENT_HEADER <= self.sector_size:
            _, flags, partition, tag, offset, length, update, crc = struct.unpack_from("<BBHIIHHI", sector, at)
            data = sector[at + SEGMENT_HEADER:at + SEGMENT_HEADER + length]
            own = zlib.crc32(data, zlib.crc32(sector[at:at + 16]))
            if len(data) != length or own != crc ^ header_crc:
                return None
            kind = "committed segment" if flags & 1 else "segment"
            return Record(kind, at, self._round(SEGMENT_HEADER + length), tag, partition, offset, update, data, own)
        kind = SMALL_RECORDS.get(sector[at])
        number, first, second, crc = struct.unpack_from("<H3I", sector, at + 2)
        if kind is None or zlib.crc32(sector[at:at + 12]) != crc ^ header_crc:
            return None
        record = Record(kind, at, self._round(SMALL_RECORD))
        if kind == "retry":
            record.number, record.offset = first, number
        elif kind != "stop":
            record.tag = first
            record.number = number if kind != "seal" else 0
            record.crcs = second if kind == "commit" else 0
        return record

    def in_order(self):
        """The log sectors with a header, in the order of the log."""
        return sorted((s for s in self.log if s.number), key=lambda s: s.number)

    def commits(self):
        """The committed segments, as (log sector's number, tag, its segments), in the order of the log."""
        done, open_tag, segments, cancelled = {}, 0, [], set()
        for sector in self.in_order():
            copy_of = None
            for r in sector.records:
                if r.kind == "retry":
                    copy_of = r
                    continue
                if r.kind in ("broken", "stop"):
                    break
                if r.tag != open_tag:
                    open_tag, segments, cancelled = r.tag, [], set()
                if r.kind == "cancel":
                    cancelled.add(r.number)
                elif r.kind == "segment":
                    if copy_of and segments and segments[-1].own_crc == r.own_crc:
                        segments.pop()                      # the original of this copy read back wrong, and now right
                    segments.append(r)
                elif r.kind == "committed segment":
                    done[r.tag] = (sector.number, [r])
                elif r.kind == "commit":
                    kept = [s for s in segments if s.number not in cancelled]
                    crc = zlib.crc32(b"".join(struct.pack("<I", s.own_crc) for s in kept))
                    if len(kept) == r.number and crc == r.crcs:
                        done[r.tag] = (sector.number, kept)
                copy_of = None
        return [(number, tag, segments) for tag, (number, segments) in sorted(done.items())]

    def partitions(self, sizes):
        """What the partitions hold, given their sizes: the pages, with the log's commits applied (JNL-18)."""
        pages = sorted((p for p in self.base if p), key=lambda p: p.page)
        assert [p.page for p in pages] == list(range(len(pages))), "a page has no copy"
        size, space = len(pages[0].content), bytearray(b"".join(p.content for p in pages))
        for _, tag, segments in self.commits():
            for s in segments:
                start = sum(sizes[:s.partition]) + s.offset
                assert s.offset + len(s.data) <= sizes[s.partition], "a segment outside its partition"
                for i, byte in enumerate(s.data, start):
                    if tag > pages[i // size].applied:
                        space[i] = byte
        return [bytes(space[sum(sizes[:i]):sum(sizes[:i + 1])]) for i in range(len(sizes))]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dump", type=Path)
    ap.add_argument("--memory", choices=("flash", "overwrite"), default="flash")
    args = ap.parse_args()
    overwrite = args.memory == "overwrite"
    region = Region(args.dump.read_bytes(), unit=16 if overwrite else 8, overwrite=overwrite)
    for i, page in enumerate(region.base):
        print(f"base {i}: " + (f"page {page.page} v{page.version}, applied {page.applied}" if page else "spare"))
    for sector in region.in_order():
        print(f"log #{sector.number}")
        for r in sector.records:
            print(f"  {r.position:5} {r.kind:18} tag {r.tag:<5} partition {r.partition} offset {r.offset:<4} "
                  f"length {len(r.data):<4} number {r.number}")


if __name__ == "__main__":
    main()
