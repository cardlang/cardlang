# CardLang VM — The storage journal

Decisions: `vm/decisions.md` (V-55, V-61). Requirements it meets: `vm/hal.md` §4 and §5.

A HAL has to give every application a persistent partition with atomic updates, transactions, read-your-writes and recovery after a power loss (HAL-6, HAL-15 to HAL-20), and persistent keys that join transactions (HAL-19, HAL-24). The host HAL keeps all of that in memory. A microcontroller has flash, and flash doesn't do any of it on its own: it's erased a sector at a time, each program unit can be written once between erases, and a power cut can leave a unit half written. Some microcontrollers have RRAM or MRAM instead, which isn't erased at all but written over in place, a line at a time, and a power cut can leave a line holding anything.

The journal is a portable C module that builds those guarantees on raw flash, with no filesystem and no heap. It keeps a base image of every partition, appends changes to a log, and folds the log back into the base image now and then. It's written for the non-volatile memory on chip in microcontrollers, of two kinds: *erase memory*, small-sector NOR flash, and *overwrite memory*, such as RRAM and MRAM (JNL-1). It fixes the formats and the rules. Every size, from the sectors to the RAM tables, is chosen by each build (§11). The walkthroughs after the terms show each operation step by step. It's tested on the host by cutting the power at every flash operation (§12).

Requirements are numbered `JNL-n`.

## How it works

The journal is given a row of flash sectors, its *region*:

```text
  base area: one sector per page, plus spares           log area
┌──────────┬──────────┬──────────┬──────────┬──────────┐┌──────────┬──────────┬──────────┐
│  page 0  │  spare   │  page 2  │  page 1  │  spare   ││   log    │   log    │   free   │
└──────────┴──────────┴──────────┴──────────┴──────────┘└──────────┴──────────┴──────────┘
```

- **Pages.** The applications' partitions are laid end to end, and that long run of bytes is cut into *pages*, each the size of a sector less a small header and a confirmation. Each page is stored in one sector of the base area, in no particular order. The sectors that hold no page, one or more, are *spares*.
- **Writing.** A write never touches the pages. It's appended to the log as a *segment*, which says "these bytes go at this offset of this partition". A transaction's segments count only once its *commit* record follows them. A power cut before the commit leaves segments that are simply ignored. A commit doesn't move anything out of the log: it's one more record, and the segments it covers stay where they are, laid over the pages at every read, until a checkpoint. That's what keeps a commit cheap. A small change costs a few dozen bytes of log, and the page rewrites, which cost a sector erase each, are gathered up and done once per checkpoint, for many commits at once.
- **Reading.** A read takes the bytes from the page, then lays over them the committed segments that change them, newest last. Two tables in RAM make that quick: the *page table* says which sector holds each page, and the *index* says which segments there are.
- **Checkpoints.** When the log or the index is getting full, a *checkpoint* writes each changed page, with its segments laid over it, into a spare sector, then erases the sector the page was in, which becomes a spare. The spares are used in turn, so pages that change often move around them all. Once every changed page is rewritten, the log's records are no longer needed, and its sectors are free, to be erased when the log reaches them again.
- **Recovery.** At every start, *recovery* reads the header at the start of each sector, to find which sector holds which page and which sectors hold the log. Whatever a power cut left half written fails its CRC and is ignored. Whatever the cut might have left half written, even if it reads right now, isn't relied on: a page is only taken from a copy that was confirmed once it was complete, and the last commit in the log is copied again. Then recovery rebuilds the index from the log, and carries on in a fresh log sector.
- **Overwrite memory.** RRAM and MRAM aren't erased. A log sector is reused by writing a new header over its old one, which makes the records of its earlier use fail their CRC. A sector that has to stop counting, such as the old copy of a page, is retired: zeros are written over its header and confirmations. And because a line cut mid-write there may change at any later start, recovery writes over whatever a cut left before anything else runs, so it can't change later.

## Terms

| Term | Meaning |
|---|---|
| Erase memory | Flash: erased a sector at a time, and each program unit written once between erases (JNL-1, JNL-2) |
| Overwrite memory | Memory written over in place, with no erase, such as RRAM and MRAM (JNL-1, JNL-31) |
| Sector | On erase memory, the smallest area that can be erased, typically 1 KB to 8 KB on the parts this is for. Getting space back means erasing a whole sector. On overwrite memory, the size the build chooses for the journal's unit of allocation (JNL-1) |
| Program unit | The smallest amount written at once, typically 1 to 16 bytes. On erase memory each is written at most once between erases (JNL-2). On overwrite memory it's the *line*, which every write rewrites whole (JNL-31) |
| Erase value | What erased flash reads as, `0xFF` on most parts. Overwrite memory has none, and the journal fills padding with `0xFF` there (JNL-1) |
| Retiring | On overwrite memory, what takes the place of erasing a sector so that it stops counting: writing over the lines that made it count (JNL-32) |
| Region | The row of sectors given to the journal, and only to it (JNL-1) |
| Partition | One application's persistent storage as the HAL presents it: a fixed number of bytes, addressed from 0. Each application has two, its data and its key map (JNL-4) |
| Logical space | All the partitions laid end to end (JNL-4) |
| Page | A piece of the logical space, as long as a sector less its header. Page 0 is the first piece, page 1 the next, and so on. A partition may start or end in the middle of a page (JNL-4) |
| Layout | The list of partitions and their sizes, with the flash geometry and the numbers of spares and log sectors. Its hash, the layout identifier, is in every header (JNL-4) |
| Base area | The first sectors of the region: one for each page, plus the spares (JNL-5) |
| Base sector | A sector of the base area. It holds one page, with a header saying which page and which version, or it's a spare (JNL-7) |
| Copy of a page | A base sector holding that page. Normally a page has one copy; during a rewrite, for a moment, two (JNL-19) |
| Base image | All the pages as the base area holds them, without the changes still in the log (JNL-5) |
| Spare | A base sector that holds no page. There are *k* of them, at least 1. The next rewrite of a page goes into the first spare after the base sector written last. A spare is erased right before it's written, unless the journal has erased it itself since it started (JNL-5, JNL-19) |
| Version | A number in a base sector's header, one higher at each rewrite of its page. Of the confirmed copies of a page, the one with the higher version is the page (JNL-7) |
| Confirmations | The last bytes of a base sector: two copies of the header CRC, programmed one after the other once the copy in it has been written and checked. They tell recovery which copy is the page, and that it's complete (JNL-7, JNL-20) |
| Applied number | A number in a base sector's header: the last commit whose segments are already in that copy of the page. Segments of later commits are laid over it when it's read (JNL-7, JNL-18) |
| Dirty sector | A sector that recovery finds holding nothing valid: erased, half written or half erased. It counts as a spare or a free log sector, and is erased right before it's next used (JNL-22) |
| Log area | The rest of the region, at least 4 sectors (JNL-5) |
| Log sector | A sector of the log area. It has a header with its log sector number, then records (JNL-8) |
| Log sector number | A number in a log sector's header, one higher for each log sector opened. Sorting by it gives the log's order. Not to be confused with a commit's sequence number (JNL-8) |
| Live record | A record still needed: part of the open transaction, or of a valid commit not yet applied to every page it changes (JNL-8) |
| Free log sector | A log sector, other than the current one, that holds no live record. The log only opens free sectors, and erases each one first (JNL-8, JNL-10) |
| Log | The records in the log sectors, in the order they were appended (JNL-9) |
| Header | The first bytes of a sector, saying what it holds, with a CRC. A base sector's header is written last, a log sector's first (JNL-7, JNL-8) |
| Record | One entry in the log: a segment, a commit, a cancel or a retry record. A record never spans two sectors (JNL-9) |
| Segment | A record carrying new bytes for one range of one partition, at most a staging buffer's worth. An update is one or more segments (JNL-9, JNL-11) |
| Commit | A record that makes a transaction's segments take effect, all at once (JNL-13) |
| Self-committing segment | The single segment of an update made outside a transaction, which is its own commit (JNL-12) |
| Cancel | A record that withdraws an update aborted inside a transaction (JNL-13) |
| Seal | A record recovery writes after its copy of the last commit, to prove the copy complete at the next start (JNL-9, JNL-22) |
| Retry record | A record naming where an earlier record starts, followed by an exact copy of that record. Recovery counts the two as one. Used when a record fails its read-back, and when recovery copies the last commit (JNL-9, JNL-10, JNL-22) |
| Staging buffer | The RAM where an update's bytes are collected before they become a segment (JNL-11) |
| Flush | Turning the staging buffer's contents into a segment on flash (JNL-11) |
| Sequence number | The number a commit takes, never reused while a record carrying it can still be read. Its segments carry it as their *tag* (JNL-13, JNL-15) |
| Page table | The RAM table of where each page is: its base sector, version and Applied number, and which sectors are spares. Built by recovery, kept current by checkpoints, used by every read (JNL-17) |
| Index | The RAM list of the log's live segments: those a read may still need. Data stays in flash; an entry only says where it is (JNL-17) |
| Checkpoint | Folding the log's committed changes into the base image, so the log's sectors can be erased and used again (JNL-19) |
| Recovery | What opening the journal does after a restart: it finds the latest consistent state, and finishes or undoes whatever a power cut interrupted (JNL-22) |

## Walkthroughs

These follow one small region through each thing the journal does. The region has two pages, two spares and four log sectors. Only what changes is shown at each step. They show erase memory. On overwrite memory nothing is erased: a log sector is opened by writing its header over the old one, the old copy of a page is retired rather than erased, and recovery settles what a cut left before anything else runs (JNL-31 to JNL-33).

```text
                    base area                                                    log area
┌────────────┬────────────┬────────────┬────────────┐   ┌────────────┬────────────┬────────────┬────────────┐
│  sector 0  │  sector 1  │  sector 2  │  sector 3  │   │  sector 4  │  sector 5  │  sector 6  │  sector 7  │
│   page 0   │   spare    │   page 1   │   spare    │   │  log #12   │   erased   │   erased   │   erased   │
│  v3  A=40  │            │  v2  A=30  │            │   │            │            │            │            │
└────────────┴────────────┴────────────┴────────────┘   └────────────┴────────────┴────────────┴────────────┘
```

`v3` is the copy's version, `A=40` its Applied number, and `#12` the log sector number. Both page copies are confirmed (JNL-7). Page 1 was last rewritten at an earlier checkpoint. The last commit so far was number 40, so the next sequence number is 41. The log is drawn as one line of records, in the order they were appended:

```text
log    [hdr #12] ░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░ erased
```

### An update on its own

An application changes a 4-byte counter at offset 100 of its data partition, with no transaction around it (JNL-11, JNL-12).

```mermaid
sequenceDiagram
    participant VM
    participant J as Journal
    participant F as Flash
    VM->>J: update_begin(partition 0, offset 100, 4 bytes)
    VM->>J: update_write(00 00 00 07)
    Note over J: the bytes wait in the staging buffer<br/>reads still return the old value
    VM->>J: update_end
    J->>F: program segment 41, self-committing
    J->>F: read it back
    F-->>J: as written
    Note over J,F: the change is durable from here
    J-->>VM: CL_OK
```

What flash and RAM hold at each step:

```text
1. The update begins, and its writes go to the staging buffer, in RAM. Flash is unchanged,
   and a read of offset 100 still returns the old value (HAL-20).

   staging  ┌──────────────────────────┐
            │ part 0 @100: 00 00 00 07 │
            └──────────────────────────┘
   log      [hdr #12] ░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░ erased

2. The update ends. The staging buffer is flushed as one segment, which takes sequence
   number 41 and carries the self-committing flag. It is its own commit.

   log      [hdr #12][seg 41 ✓ part 0 @100 +4] ░░░░░░░░░░░░░░░░░░░░░░░ erased
   index    seg 41  part 0 @100 +4  committed

3. Once that record is programmed and reads back right, the change is durable.
```

### A read

The application reads offset 96 to 111 of the same partition (JNL-17, JNL-18).

```text
1. The layout says offset 96 is in page 0. The page table says page 0 is in sector 0,
   with Applied number 40.

2. The bytes come from sector 0:          00 00 00 00 │ 00 00 00 06 │ 11 22 33 44 │ 55 66 77 88
                                          96            100           104           108
3. Seg 41 changes bytes 100 to 103, and
   its commit, 41, is above 40, so it
   is laid over them:                     00 00 00 00 │ 00 00 00 07 │ 11 22 33 44 │ 55 66 77 88
```

No header is read and the log isn't searched: the page table and the index already say where everything is.

### A transaction

An application changes 300 bytes at offset 200, then 2 bytes at offset 8, in one transaction. The staging buffer holds 256 bytes (JNL-13).

```mermaid
sequenceDiagram
    participant VM
    participant J as Journal
    participant F as Flash
    VM->>J: txn_begin
    Note over J: the transaction takes number 42
    VM->>J: update 0: 300 bytes at offset 200
    J->>F: program segment 42, update 0, 256 bytes (the buffer is full)
    VM->>J: update 0 ends
    J->>F: program segment 42, update 0, the last 44 bytes
    VM->>J: update 1: 2 bytes at offset 8, and ends
    J->>F: program segment 42, update 1, 2 bytes
    Note over J: three segments pending<br/>only reads inside the transaction see them
    VM->>J: txn_commit
    J->>F: program commit 42, covering 3 segments
    J->>F: read it back
    F-->>J: as written
    Note over J,F: all three changes take effect here, together
    J-->>VM: CL_OK
```

What flash and RAM hold at each step:

```text
1. The transaction begins, and takes sequence number 42.

2. Update 0 writes 300 bytes. The staging buffer fills at 256, and is flushed.
   log      [hdr #12][seg 41 ✓][seg 42 u0 @200 +256] ░░░░░░░░░░░░░░░░░░░░ erased

3. Update 0 ends, and the last 44 bytes are flushed.
   log      [hdr #12][seg 41 ✓][seg 42 u0 @200 +256][seg 42 u0 @456 +44] ░░░░ erased

4. Update 1 writes 2 bytes at offset 8, and ends.
   log      [hdr #12][seg 41 ✓][seg 42 u0 …][seg 42 u0 …][seg 42 u1 @8 +2] ░░ erased
   index    seg 42 u0 @200 +256  pending
            seg 42 u0 @456 +44   pending
            seg 42 u1 @8   +2    pending

   Reads inside the transaction see all three (read-your-writes). They don't count
   anywhere else yet: after a restart, nothing would find them.

5. The transaction commits. One commit record names the number, how many segments it
   covers, and a CRC of their CRCs.
   log      [hdr #12][seg 41 ✓][seg 42 u0][seg 42 u0][seg 42 u1][commit 42 ×3] ░ erased
   index    the three segments are now committed
```

**If it aborts instead,** step 5 writes nothing. The three segments are dropped from the index, and stay in the log with no commit, where nothing reads them again. The next transaction takes number 43, not 42.

### A power cut during a transaction

The power goes while the commit record of step 5 is being programmed (JNL-3, JNL-22).

```mermaid
sequenceDiagram
    participant VM
    participant J as Journal
    participant F as Flash
    VM->>J: txn_commit
    J-xF: program commit 42
    Note over F: power cut: the commit record is half written
    Note over VM,F: the device restarts, and the platform opens the journal
    J->>F: read every sector's header
    J->>F: read log sector 12, record by record
    F-->>J: segment 41, three segments 42, then a record whose CRC fails
    Note over J: segment 41 is its own commit, and stays<br/>segments 42 have no valid commit, and are dropped
    Note over J: the end of log sector 12 may be torn,<br/>so writing moves to a fresh sector
    J->>F: erase sector 5, program log header 13
    Note over J: the next sequence number is 43
    J-->>VM: ready: the VM can be loaded
```

What flash and RAM hold at each step:

```text
1. At the cut, the commit record is half written.
   log      [hdr #12][seg 41 ✓][seg 42 u0][seg 42 u0][seg 42 u1][▓▓▓▓▓▓] ░ erased

2. At the next start, recovery reads the log. The half-written record fails its CRC.
   Segments tagged 42 have no valid commit, so they're dropped. Seg 41 is its own commit.
   index    seg 41  part 0 @100 +4  committed

3. The rest of sector #12 might be partly programmed, so nothing more is written there.
   Recovery closes it, and opens the next log sector now, erased and given a header.
   log      [hdr #12][seg 41 ✓][seg 42 …×3][▓▓▓▓▓▓] ░ │ [hdr #13] ░░░░░░░░░░░ erased

4. The next sequence number is 43: one more than the highest seen, even in a dropped
   segment, so a later commit can never claim seg 42's leftovers.
```

The partition reads as it did before the transaction. **If the cut comes just after the commit record is fully programmed,** recovery finds commit 42 with its three segments and the right CRC, and the partition reads as it did after the transaction. Either way, it's all or nothing.

### A checkpoint

This continues from the transaction above, which committed. The log is getting full, so a checkpoint folds it into the pages (JNL-19). Segments 41 and 42 change page 0 only, and the highest committed number in the log is 42.

Each column is a step, and each row a sector, with the page table and the spares in RAM at the bottom. Bold marks what the step changes.

| | Before | 1. Copy into a spare | 2. Confirm and switch | 3. Erase the old copy | 4. The log is free |
|---|---|---|---|---|---|
| **Sector 0** | page 0, v3, A=40 | page 0, v3, A=40 | page 0, v3, A=40 | **erased** | erased |
| **Sector 1** | spare | **page 0, v4, A=42** | page 0, v4, A=42, **confirmed** | page 0, v4, A=42, confirmed | page 0, v4, A=42, confirmed |
| **Sector 2** | page 1, v2, A=30 | page 1, v2, A=30 | page 1, v2, A=30 | page 1, v2, A=30 | page 1, v2, A=30 |
| **Sector 3** | spare | spare | spare | spare | spare |
| **Sector 4** | log 12: segs 41, 42, commit 42 | log 12 | log 12 | log 12 | log 12, **nothing live: the log carries on here** |
| **Sector 5** | erased | erased | erased | erased | erased |
| **Sector 6** | erased | erased | erased | erased | erased |
| **Sector 7** | erased | erased | erased | erased | erased |
| *Page 0 is in* | sector 0 | sector 0 | **sector 1** | sector 1 | sector 1 |
| *Spares* | sectors 1, 3 | sector 3 | sector 3 | **sectors 0, 3** | sectors 0, 3 |
| *Index* | segs 41, 42 | segs 41, 42 | segs 41, 42 | segs 41, 42 | **empty** |

1. **Copy into a spare.** The sector written last is sector 0, the copy with the highest Applied number, so page 0 goes into sector 1, the first spare after it. Sector 1 is erased first, because the journal hasn't erased it itself since it started. Then sector 0's bytes go in with segments 41 and 42 laid over them, a chunk at a time, and the header last, with version 4 and Applied number 42.
2. **Confirm and switch.** Sector 1 reads back right, so its two confirmations are programmed and read back, one after the other, and the page table points page 0 at it, recording it as the sector written last. Reads use the new copy from here on. They no longer lay segments 41 and 42 over it, because its Applied number is 42.
3. **Erase the old copy.** Sector 0 is erased, and becomes a spare that the journal knows it erased itself.
4. **The log is free.** Commits 41 and 42 are now applied to page 0, so their records are no longer live, and the index is empty. The log carries on in sector 4, the current one. Other log sectors holding only folded records would now be free, and erased only when the log next opens them: an erase only ever comes right before a sector is used.

The next checkpoint that changes a page writes it into sector 3, the first spare after sector 1, so busy pages go round all the spares.

### A checkpoint cut short

Wherever the power goes during the checkpoint above, the next start's recovery finds a consistent state (JNL-20, JNL-22).

```text
Cut during step 1 above, or in step 2 before the first confirmation is started:
   │ page 0  v3 ✓ A=40 │ page 0  v4 ? A=42  │ page 1  v2 ✓ A=30 │ spare │
   Sector 1 isn't confirmed, so page 0 is in sector 0, even if sector 1 reads valid.
   The log still holds segs 41 and 42, so reads lay them over it as before.

Cut while a confirmation is programmed, or during step 3, erasing sector 0:
   │ page 0  v3 ✓ A=40 │ page 0  v4 ✓? A=42 │ page 1  v2 ✓ A=30 │ spare │
   If sector 1's second confirmation reads right, sector 1 is the page: its first
   confirmation is complete, so it stays recognisable even if the second fades. If not,
   sector 0 is, whole because its erase hadn't started. Recovery erases the other one
   before it touches the log, so a later start can never go back to it.
```

`✓` marks a copy with both confirmations, and `?` one that may read either way.

### Recovery at start

Every start runs recovery, whether the last run ended cleanly or not (JNL-22). It reads flash once, rebuilds what RAM held, and copies the last commit again if the power might have cut it:

```text
   flash                                  RAM
   ┌────────────────────────────┐
   │ base sector headers and    │ ──────► page table: each page's confirmed copy, version
   │ confirmations              │         and Applied number; the spares; the sector written last
   │ log sector headers         │ ──────► the log's order
   │ log records                │ ──────► index: the committed segments
   │                            │ ──────► the next sequence number
   └────────────────────────────┘
   the last commit, if nothing follows it in its sector, is copied into a fresh log sector
   and sealed, and writing carries on there; then the HAL destroys orphaned backend keys
```

### The life of a sector

Every sector of the base area goes round the same cycle. A spare is erased, unless the journal erased it itself since it started, and becomes a copy of a page at a checkpoint, once its header is written, read back and confirmed. A later checkpoint confirms a newer copy of the page, and the old copy is erased and becomes a spare again. A power cut or a failed read-back while a spare is written leaves it a spare (JNL-7, JNL-19, JNL-22):

```mermaid
stateDiagram-v2
    state "Spare" as Spare
    state "Being written" as Writing
    state "Confirmed copy" as Copy
    [*] --> Copy: format
    [*] --> Spare: format
    Spare --> Writing: a checkpoint takes it
    Writing --> Copy: written, checked, confirmed
    Writing --> Spare: power cut, or bad read-back
    Copy --> Spare: newer copy confirmed, erased
```

A log sector is opened when the log needs room: erased, and given a header. It's closed when it's full, when a record in it fails its read-back, or at the next start, since recovery never appends to a sector it found. Once a checkpoint has folded all of its records into the pages, it's free again, and is erased only when the log opens it next (JNL-8, JNL-10, JNL-19, JNL-22):

```mermaid
stateDiagram-v2
    state "Free" as Free
    state "Open" as Open
    state "Closed" as Closed
    [*] --> Free: format
    Free --> Open: erased, header written
    Open --> Closed: full, bad read-back, or a restart
    Open --> Free: a checkpoint folds it
    Closed --> Free: a checkpoint folds it
```

## 1. What it assumes about memory

**JNL-1 The memory.** The journal is given a region of non-volatile memory through a small interface: read, program and, on erase memory, erase, plus the geometry:
- the **kind:** *erase memory*, flash, which has to be erased before it's programmed again, or *overwrite memory*, such as RRAM and MRAM, which is written over in place and has no erase;
- the **sector size:** on erase memory, the unit of erase, typically 1 KB to 8 KB on the parts this is meant for (§15). Overwrite memory has no sectors of its own, and there it's a whole number of lines, chosen by the build as the unit the journal allocates;
- the **program unit,** the smallest amount written at once, typically 1 to 16 bytes. Every program covers whole units, aligned. On overwrite memory it's the *line:* what the memory rewrites whole whenever any byte of it is written, such as the 16 bytes that share one error-correcting code on the nRF54L15;
- the **erase value,** `0xFF` on most flash. Overwrite memory has none. There, the journal writes `0xFF` wherever this document leaves a byte at the erase value, so the formats are the same on both kinds.

The region is a whole number of sectors, and only the journal can reach it. Reading is fast and random-access, as it is for memory mapped into the address space.
*Serves: V-55.*

**JNL-2 Each unit is programmed once.** On erase memory, between two erases of its sector, the journal programs each program unit at most once, and never programs a unit that reads as anything but the erase value. Parts with error-correcting codes on flash forbid writing a unit twice, so the journal never relies on clearing bits that were already set.

On overwrite memory, the journal writes each line at most once per use of its sector, apart from the few writes that settle what a cut left or retire a sector (JNL-33, JNL-32), and never relies on what a line held before it writes it. Every structure starts on a line and is padded to whole lines, so a write never rewrites a line of another structure.
*Serves: V-55.*

**JNL-3 What a power cut does to erase memory.** The journal assumes the worst a power cut can do to one operation, within what flash physics allows:
- a cut **during a program** leaves each unit of that program somewhere between erased and fully written: some of the bits it was to program may be missing. A unit that reads right now may lose more of them by a later start;
- a cut **during an erase** leaves each unit of the sector somewhere between its old content and erased, and may lose more bits by a later start. The sector is never trusted as erased;
- a program that **fails its read-back** without a cut behaves the same way: some bits didn't take;
- operations that finished before the cut are complete and stay complete.

**Bits only move towards the erase value, never away from it.** Programming adds charge to a cell. A cell left short of charge, by a cut or a failed program, can only lose more over time, never gain it. So a unit that reads right now may read wrong later, but one that reads wrong, or erased, never later reads as what was written. Recovery relies on that: a record it finds invalid stays invalid, and only what it finds valid needs protecting against fading later.

Every structure the journal writes is checked with a CRC when it's read back after a restart, and a structure that fails its check is treated as never written.
*Serves: HAL-6; TXN-13, RTF-10.*

**JNL-31 What a power cut does to overwrite memory.** RRAM and MRAM give no promise like flash's, and the journal assumes the worst:
- a cut **during a write** leaves each line the write covers old, new or anything else, and such a line may read differently at every later start, in any direction: what reads wrong now may read right later, and the other way round;
- a write that **fails its read-back** without a cut behaves the same way;
- the lines a write doesn't cover are untouched, and writes that finished before the cut are complete and stay complete;
- a read returns bytes. A line the memory can't correct must read as some value rather than stop the device, and making sure of that is the platform's job, in its flash interface (JNL-1).

So the argument of JNL-3 fails here: a record that recovery finds invalid may turn valid at a later start, after the applications have run without it. Overwrite memory gives the journal a tool that flash lacks instead: whatever recovery found invalid, it can write over, and a finished write stays as written. Recovery settles, before anything else runs, every place where a cut may have left something that could change later (JNL-33). The rest of the journal then works as on erase memory.

With no erase, two things erasing does on flash are done differently:
- **telling a sector's new records from old ones:** every record's CRC is tied to its log sector's header (JNL-9), so once a sector gets a new header, the records of its earlier uses fail their CRC, as if erased;
- **making a sector stop counting:** it's retired (JNL-32).
*Serves: V-61; HAL-6; TXN-13, RTF-10.*

**JNL-32 Retiring.** On overwrite memory, where a sector has to stop counting, the journal retires it, by writing zeros over what makes it count, each write read back:
- **a base sector:** its first confirmation, then its second, then its page header. Once its first confirmation is gone, it's never taken as a copy of a page (JNL-22 step 3);
- **a log sector:** its log header, or a new log header written over it, which makes all of its records fail their CRC (JNL-9).

A base sector is retired where erase memory would erase it so that it stops counting: the old copy of a page once a checkpoint has confirmed the new one (JNL-19 step 2.5), a copy whose rewrite fails its read-back (step 2.4), the copies recovery doesn't take (JNL-22 step 3), and every sector when a region is formatted (JNL-6). Leaving the old copy would not do: a new copy whose second confirmation was cut, and read valid at one start, may read invalid at a later one, which would then take the old copy back, though the log segments it needs may be gone. A spare is written without being retired first: until its new header is written, the new content under any old header fails its data CRC.

A retiring cut short leaves the sector to be retired again at the next start: a rejected copy is rejected again, and a format is started again.
*Serves: V-61; HAL-6.*

## 2. The region

**JNL-4 Partitions and the logical space.** The platform describes, at build time, a fixed list of partitions and their sizes. Each application has two:
- its **data partition**, as large as its image's persistent size (HAL-15);
- its **key map,** where the HAL keeps its persistent keys (§9).

The partitions are laid end to end in one *logical space*, which is cut into *pages*, each as large as a sector minus a page header. A partition may share a page with its neighbours. The list of sizes, with the memory's kind and geometry (sector size, program unit and erase value) and the numbers of spares and log sectors, gives the *layout*, and a hash of it, the *layout identifier*, goes into every header the journal writes, so that a region formatted for one layout is never read as another.
*Serves: HAL-5, HAL-15.*

**JNL-5 The sectors.** The region is split into two areas with fixed roles:

| Area | Sectors | Holds |
|---|---|---|
| Base | one per page, plus *k* spares, at least 1 | The *base image:* each page, with the log's changes up to some point applied. A page can live in any sector of the area, and moves at every rewrite, so which sectors are spares changes too |
| Log | at least 4 | The *log:* records of changes, appended in order, through the sectors in turn |

How many sectors each area has is chosen by the build (§11).
*Serves: V-55.*

**JNL-6 A new region.** A partition that has never been written reads as zeros (HAL-15). Formatting erases the whole region, or on overwrite memory retires every sector of it (JNL-32), then writes every page as zeros, with version 1 and Applied number 0, confirmed (JNL-7), into the first base sectors in page order, and then the first log sector's header. The remaining base sectors are the spares. That header comes last: a region with no valid log header isn't formatted yet, so a cut during formatting leads to formatting again on the next start.
*Serves: HAL-15; VEX-5.*

## 3. The formats

All integers are little-endian. A CRC is CRC-32 (the IEEE 802.3 polynomial, reflected, as zlib computes it). Every header and record starts on a program-unit boundary, and its length is rounded up to whole units. The padding is left at the erase value.

**JNL-7 The page header.** A base sector starts with a 32-byte header:

| Field | Bytes | Meaning |
|---|---|---|
| Magic | 4 | `CLJP` |
| Layout | 4 | The layout identifier (JNL-4) |
| Page | 4 | The page it holds |
| Version | 4 | One more than the previous copy of this page |
| Applied | 4 | The highest commit sequence number applied to it (JNL-19) |
| Data CRC | 4 | The CRC of the page's content, the rest of the sector |
| Reserved | 4 | Erase value |
| Header CRC | 4 | The CRC of the 28 bytes before it |

The header is programmed *last*, after the page's content, so a page whose rewrite was cut has no valid header.

The sector ends with two *confirmations*, each the header CRC again, in ⌈4⌉ bytes padded with the erase value: the *first*, then the *second*, at the very end. Once the header and the content read back right, the first confirmation is programmed and read back, then the second, and only then is the old copy of the page erased, on erase memory (JNL-19). The page's content stops before the confirmations, and the data CRC doesn't cover them.

The two tell recovery how far a copy got. A copy whose first confirmation is valid is complete, because the confirmation is only started once the rest is programmed and checked. But that confirmation may be the program the power cut, reading right now and wrong at a later start (JNL-3). A valid second confirmation proves the first one complete, because it was started after the first read back, so a copy with a valid second confirmation can always be recognised by its first, even if the second fades later. Recovery uses both (JNL-22 step 3).
*Serves: HAL-6.*

**JNL-8 The log sector header.** A log sector starts with a 16-byte header: the magic `CLJL`, the layout identifier, the *log sector number*, and a CRC of the 12 bytes before it. The log sector number goes up by one for each attempt to open a log sector, for the life of the region, including attempts whose header doesn't read back, and sorting the log sectors by it gives the log's order. A header that the power cut may read valid only at a later start, with a number that a later attempt also used. No record ever follows such a header, because records only go into a sector whose header has read back, so the two can be sorted either way.

A record is *live* while it's still needed: it belongs to the open transaction or update, or to a valid commit that isn't yet applied to every page it changes (JNL-18). The original record that a live copy names (JNL-10) is live too, so that the two count once for as long as either can be read. An older copy of the same original, which a newer copy replaced (JNL-22 step 5), isn't. A log sector other than the current one is *free* when it holds no live record. That covers a sector all of whose commits a checkpoint has folded into the pages, one holding only records that never counted, and one with no valid header. A free sector's records are still read at a start, but change nothing.

On overwrite memory, a log sector is opened by writing its new header over whatever header it had. The records left from its earlier uses then fail their CRC (JNL-9).

**JNL-9 The records.** After its header, a log sector holds records, back to back. A sector's log ends at the first record that isn't valid: one whose first unit reads as the erase value, one that fails its CRC, or a stop record.

**Every record's CRC is tied to its log sector's header.** A record's CRC field holds the CRC of the bytes it covers, XORed with the header CRC of the log sector it's in. Taking the header CRC out again gives the record's *own CRC*. On overwrite memory, that's what makes the records of a sector's earlier uses fail their check once it has a new header (JNL-31): two headers of one layout differ only in their 4-byte log sector number, and CRC-32 tells apart any two inputs that differ in 32 bits or fewer, so their header CRCs always differ. On erase memory it changes nothing, but the format is the same on both kinds.

Two records are *the same record* when they're equal byte for byte except their CRC fields, and their own CRCs are equal, whichever sectors they're in. A commit's *Records CRC* is over the covered segments' own CRCs, so it doesn't depend on where they are.

**A segment** carries new bytes for a range of one partition:

| Field | Bytes | Meaning |
|---|---|---|
| Type | 1 | `0x5E` |
| Flags | 1 | Bit 0: self-committing (JNL-12) |
| Partition | 2 | Its number in the layout |
| Tag | 4 | The sequence number of the commit it belongs to (JNL-13) |
| Offset | 4 | Where the bytes go in the partition |
| Length | 2 | How many bytes follow the header, at most the staging size (JNL-11) |
| Update | 2 | The number of the atomic update it belongs to, within its transaction |
| CRC | 4 | The CRC of the 16 bytes before it and of the bytes that follow |
| Data | *Length* | The new bytes |

**A commit** makes a transaction's segments take effect:

| Field | Bytes | Meaning |
|---|---|---|
| Type | 1 | `0xC0` |
| Reserved | 1 | Erase value |
| Count | 2 | How many segments it covers |
| Sequence | 4 | Its sequence number, the tag of those segments |
| Records CRC | 4 | The CRC of the covered segments' CRCs, in log order |
| CRC | 4 | The CRC of the 12 bytes before it |

**A cancel** withdraws the segments of one atomic update inside an open transaction (JNL-13): type `0xCA`, a reserved byte, the update number (2 bytes), the tag (4 bytes), 4 reserved bytes and a CRC of the 12 bytes before it.

**A retry record** says that the record right after it is an exact copy of a record written earlier, and where that one starts (JNL-10):

| Field | Bytes | Meaning |
|---|---|---|
| Type | 1 | `0xA9` |
| Reserved | 1 | Erase value |
| Offset | 2 | Where the earlier record starts, in bytes from the start of its sector |
| Log sector number | 4 | The log sector the earlier record is in |
| Reserved | 4 | Erase value |
| CRC | 4 | The CRC of the 12 bytes before it |

**A seal** follows a copy that recovery makes of the last commit (JNL-22 step 5): type `0x5A`, a reserved byte, 2 reserved bytes, the tag of the commit (4 bytes), 4 reserved bytes and a CRC of the 12 bytes before it. It means nothing in itself. Its only use is to be a record after the copy, which proves at the next start that the copy was programmed to the end.

**A stop** ends a sector's log on overwrite memory, where recovery settles it (JNL-33): type `0xE0`, 11 reserved bytes and a CRC of the 12 bytes before it. Nothing is ever written after it in its sector.

The type codes are neither `0x00` nor `0xFF`, so a record can't be mistaken for erased flash, whatever the erase value, or for a retired one.
*Serves: HAL-6, HAL-17, HAL-19.*

## 4. Writing

**JNL-10 Appending.** Records are appended at the end of the current log sector. A record that doesn't fit in what's left of it goes to the start of a new log sector. Opening a log sector means taking the next free one after the current one, going round the log area (JNL-8), then erasing it, on erase memory, and programming and reading back its header, with the next log sector number. A header that doesn't read back leaves the sector dirty, its number used up, and the next free one is taken. When every free sector has failed once, each is tried once more, erased again first on erase memory, so a single failure never leaves the log without a sector. The journal never opens a sector that holds live records: if no free sector is left, the change that needed one fails, as below.

**Reading back.** After programming a record, the journal reads it back and compares. If it doesn't read back as written, the journal closes that sector, opens a new one, and writes there a retry record naming where the failed record starts (JNL-9), reads that back, then writes the record again, the same record (JNL-9). The failed copy may still turn out readable after a restart, as unstable bits settle, so recovery counts the two as one, the copy (JNL-22). Only a retry record makes two records one: a transaction may write the same bytes to the same range twice on purpose, and those two segments both count.

**Closing a sector.** A sector is closed, and the next record goes to a new one, after any record in it fails its read-back, whether or not it's written again. A record whose read-back failed may read wrong at a later start, and a start stops reading a sector at the first record that does (JNL-22), so nothing may follow it.

If the record written again fails too, or there's no free sector for it, the flash is failing:
- **a segment or a cancel** fails its transaction, or its update on its own, with `CL_COMMIT_FAILED` (JNL-16). That's safe, because no commit covers its segments, so they can never count. The journal writes none of that transaction's later records;
- **a commit record, or a self-committing segment,** gives `CL_FATAL`. The journal can't take back a commit it may have written, so whether the change is in is as undecided as after a power cut during the commit. Recovery at the next start settles it, all or nothing (JNL-25).
*Serves: HAL-19.*

**JNL-11 Atomic updates.** An atomic update (HAL-17) collects what's written to it in a RAM *staging buffer*, whose size the build chooses. Writes that continue where the previous one ended are added to it. The buffer is *flushed*, its bytes becoming one segment appended to the log:
- when a write doesn't continue where the previous one ended;
- when a byte arrives that doesn't fit in it, so an update that exactly fills the buffer is still one segment, flushed at its end;
- when the update ends, always, inside a transaction or not.

So an update that has ended has all its bytes on flash, and reads never need to look at the staging buffer: an open update is invisible to them anyway (HAL-20). Two updates never share a segment, because each segment carries one update number.

The bytes of the range that the update never writes keep their value, as HAL-17 asks: no segment covers them. The VM writes an update from start to end in order, so a small update is usually a single segment, and a large one is several, which may lie in different log sectors.

`cl_journal_update_begin` refuses a range longer than the atomic capacity (JNL-14) with `CL_TXN_CAPACITY`, before anything is written, as HAL-17 asks. An update with nothing written to it writes nothing at all.

An aborted update's staging buffer is emptied without a flush. Segments it had already flushed are never committed (JNL-13).
*Serves: HAL-17, HAL-20.*

**JNL-12 An update on its own.** An atomic update outside a transaction is a transaction of one update. When it ends:
- if its only segment is the one flushed at its end, that segment gets the self-committing flag, and is its own commit. This is the common case, such as a counter going up: one record, a 20-byte header and the data, rounded up to the program unit;
- otherwise a commit record follows the final flush.

Either way, the record that ends it is the moment it takes effect: before it's fully programmed the update didn't happen, and after it the update did.
*Serves: HAL-17; STA-11.*

**JNL-13 Transactions.** A transaction (HAL-19) takes the next sequence number when it begins, and every segment written while it is open carries that number as its tag:
- **its updates** are numbered from 0, in the segments' `Update` field;
- **an update aborted inside it** (HAL-17's `cl_hal_update_abort`), after some of its segments were flushed, appends a cancel record for that update number, so recovery leaves those segments out. The C VM never does this: it aborts an update only after a trap, which aborts the transaction too. The cancel record is there so that the journal is correct for any caller of the HAL;
- **the commit** appends the commit record. Every update has already ended and flushed, so there's nothing left in the staging buffer. It counts the transaction's segments, leaving out cancelled ones, and its CRC covers theirs. A record written again is the same record, with the same own CRC (JNL-9, JNL-10). Programming it is the moment the transaction takes effect. A transaction that wrote no segments writes no commit record;
- **an abort** writes nothing. The transaction's segments stay in the log with no commit, and nothing ever reads them again.

A sequence number is never reused while a record carrying it can still be read, even one from a transaction that aborted, so leftover segments can't be counted into a later commit (JNL-15). A transaction holds at most 65,536 updates, the range of the `Update` field; one more is `CL_TXN_CAPACITY`.
*Serves: HAL-19; TXN-1 to TXN-16.*

**JNL-14 Room for a transaction.** A transaction, or an update on its own, may write up to the *transaction capacity* *T*, in bytes of records, and add up to the *index allowance* *A* of entries to the index (JNL-17). Both are choices of the build (§11).

Room in the log is counted in whole free log sectors: those, other than the current one, that hold no live record (JNL-8). Whatever is left in the current sector is a bonus the count leaves out. A sector is sure to take *u* = log sector payload − *R* bytes of records before one doesn't fit, where *R* is the largest record: a full staging buffer with its header, rounded up to the program unit. So *T* bytes of records need at most ⌈*T* / *u*⌉ new sectors, and one more is kept for a retry (JNL-10). Before a transaction or an update begins, the journal makes sure that at least ⌈*T* / *u*⌉ + 1 log sectors are free, and at least *A* index entries. If not, it runs a checkpoint first (§6). One transaction's records fill what's left of the sector it starts in, ⌈*T* / *u*⌉ more sectors, and one for a record written again: ⌈*T* / *u*⌉ + 2 sectors in all. At a start, recovery may need one more for its copy of that transaction's commit, after a checkpoint that folds everything else has freed every other sector (JNL-22). So *T* is at most (*L* − 3) × *u*, and the log has at least 4 sectors. A newer copy of the same commit takes the place of an older one, so copies never need more than that one sector.

A power cut needs no margin: it ends the transaction it interrupts, and the check before the next one counts whatever sectors the cut used up. A second retry in one transaction may find no free sector left, and then the transaction fails (JNL-10), because the journal never opens a sector that holds live records.

A transaction that goes over *T* or *A* gets `CL_TXN_CAPACITY` at the write that goes over it (HAL-19). The *atomic capacity* that `cl_hal_atomic_capacity` reports is the largest update whose segments, written in order as the VM writes them, and a commit, fit in *T* and *A* on their own. An image whose largest atomic write is above it is refused at load (IMG-11). An update written out of order makes more, smaller segments, and may get `CL_TXN_CAPACITY` below the atomic capacity.
*Serves: HAL-17, HAL-19; STA-13.*

**JNL-15 The sequence numbers.** The next sequence number is one more than the largest recovery sees: in the tags of valid segments, committed or not, in commits, and in the pages' Applied fields. A number whose last records were erased when their sector was reused, or on overwrite memory left behind its new header, may come back, which is harmless: nothing can read those records again. On overwrite memory, a cut while a sector's new header is written could later bring its old header back, with the old records, whose numbers may have been taken again. Two writes of recovery prevent it, before the number is chosen (JNL-33): a sector whose header doesn't read valid gets a new one, and a sector whose new header reads valid, but has no records yet, gets a stop right after it, over the first line of the old use's first record, so none of the old records can be read again. It's a 32-bit number. At one commit a second it lasts 136 years.

**JNL-16 A commit that fails.** If a segment or a cancel can't be programmed and read back, even when written again, its transaction, or its update on its own, fails with `CL_COMMIT_FAILED`, and is rolled back, as HAL-19 asks: no commit record is written, so its segments never count. The VM reports it as a trap. The sectors involved are closed (JNL-10), and become free, since none of their records count. A commit record that can't be written gives `CL_FATAL` instead (JNL-10), and the platform stops, as after a power cut.
*Serves: HAL-19.*

## 5. Reading

**JNL-17 The page table and the index.** RAM holds two tables, which recovery builds (JNL-22) and reads use (JNL-18), so a read never searches flash.

The *page table* has one entry per page: the base sector holding the page's current copy, and that copy's version and Applied number. It also lists the spares, the base sectors no page is in, marking those the journal has erased itself since it started, and names the base sector written last, where the rotation of JNL-19 continues from. An entry is about 10 bytes, so the table of a 3-page layout is about 30 bytes. Recovery builds it, and after that only a checkpoint changes it (JNL-19, JNL-22).

The *index* lists the log's live segments, one entry each: the partition, the offset and length, where the data is in flash, its tag, which a read compares with a page's Applied number, and the segment's state. A segment is:
- *committed;*
- *pending*, written by a closed update of the open transaction;
- *open*, written by the update that is still open.

The index has a fixed number of entries, chosen by the build, at about 20 bytes each: the partition (2 bytes), offset (4), length (2), flash address (4), tag (4), update number (2) and state (1). For a record written again, the flash address is the copy's, never the failed record's (JNL-10). Uncommitted segments of aborted transactions aren't in it.

**Covered entries are dropped.** When a commit takes effect, every entry of an earlier commit whose range lies wholly inside one segment of this commit, in the same partition, is removed from the index. Entries of the same commit are never dropped: a transaction may write a range, then part of it again, and the later segment, lying inside the earlier one, must stay on top. A read lays the newer segment over the same bytes anyway, so the older one can never change what a read returns, and a checkpoint doesn't need it either. Only a committed segment covers: until its commit, an abort may still need the older entry. Partial overlaps keep both entries. So a range that's written over and over, such as a counter, holds a single entry however often it changes, and the index fills with the number of distinct ranges changed since the last checkpoint, not with the number of writes. Which entries are dropped depends only on offsets and lengths, never on the data (HAL-16).
*Serves: HAL-16, HAL-20.*

**JNL-18 What a read returns.** Reading a range of a partition finds, from the layout, the page or pages the range lies on, and from the page table, the sector each page is in. It takes the bytes from there, then lays over them, in log order:
- every committed segment whose commit came after the page's Applied number in the page table;
- every pending segment of the open transaction (read-your-writes, HAL-16).

Open segments are left out, so a read never sees an update that is still open (HAL-20). `cl_hal_copy` (HAL-18) copies a chunk at a time into an open update: it reads a chunk of the source, then writes it. Reads leave the open update out (HAL-20), so every chunk is read as it was before the copy began, and an overlapping copy behaves as if the whole source were read first, with no buffer the size of the copy.

Which segments a read looks at depends only on offsets and lengths, never on the bytes stored, and reading flash takes the same time whatever it holds. A read's time therefore doesn't depend on the data it returns (HAL-16).
*Serves: HAL-16, HAL-18, HAL-20; TXN-4, PLT-31.*

## 6. Checkpoints

**JNL-19 What a checkpoint does.** A checkpoint folds committed changes from the log into the base image, so the log's sectors become free. It runs only when no transaction and no update is open. Normally it folds every commit. At a start, when the last commit may rest on a program the power cut, it folds every commit but that one (JNL-22):
1. Let *S* be the highest sequence number among the commits it folds.
2. For each page that a folded commit changes, with a commit above the page's `Applied` number, in increasing page order:
   1. take the next spare: the first spare after the base sector written last, going round the base area. On erase memory, erase it, unless the journal has erased it itself since it started: an erase finished in this run is sure to be complete, while a sector found erased at a start may hold an erase the power cut (JNL-3). On overwrite memory, it's written as it is (JNL-32);
   2. write the page's new content into it, a chunk at a time: the old content with every folded segment laid over it, in log order. The data CRC is computed as it goes;
   3. program the header, with the version one higher and `Applied` set to *S*;
   4. read the sector back and check both CRCs. If they're right, program the first confirmation (JNL-7) and read it back, then the second, and read it back. Then point the page's entry in the page table at the new copy, with its new version and Applied number, and record it as the base sector written last. From here on, reads use the new copy. If anything reads back wrong, the sector is erased and goes back to being a spare that the journal has erased itself, or on overwrite memory is retired, and the page is tried again in the next spare. If that fails too, the checkpoint stops with `CL_FATAL`, every page still in a confirmed copy;
   5. on erase memory, erase the sector the page was in, and record it in the page table as a spare the journal has erased itself. On overwrite memory, retire it, and it's a spare (JNL-32).
3. Every folded commit is now applied to every page it changes, so its records are no longer live, and every log sector that held only such records is free (JNL-8). The log carries on in the current sector. Freed sectors aren't erased now, but when the log next opens them, so a log sector is erased once per use.

Taking spares in turn spreads the rewrites over all the spares and the sectors the changed pages leave, rather than always the same few.

A checkpoint needs no RAM beyond a chunk buffer.
*Serves: HAL-6.*

**JNL-20 A checkpoint cut short.** Each step leaves something recovery can resolve (JNL-22 step 3):
- **cut before the first confirmation is started** (steps 2.1 to 2.4): the new copy isn't confirmed. The old copy, with both confirmations, is the page, and the log still holds every segment;
- **cut during the first confirmation:** it may read valid, for now. The second isn't there, so the old copy, which has it, is the page;
- **cut during the second confirmation:** the first is complete. If the second reads valid, the new copy is the page, and stays recognisable by its first confirmation even if the second fades. If it doesn't, the old copy is the page, still whole because its erase hadn't started;
- **cut in step 2.5,** erasing the old copy: the new copy has both confirmations, and is the page.

Whichever copy recovery takes, it erases the others before it touches the log (JNL-22 step 3). On overwrite memory it retires them instead (JNL-32). A later start can then never go back to a copy that needs log segments a checkpoint has since freed.

A segment applies to a page only if its commit is above the page's `Applied` number. That's what makes a page's rewrite independent of the others, so a checkpoint cut short can be finished page by page.
*Serves: HAL-6; TXN-13.*

**JNL-21 When checkpoints run.** A checkpoint runs:
- before a transaction or an update begins, when fewer than ⌈*T* / *u*⌉ + 1 log sectors, or fewer than *A* index entries, are free (JNL-14);
- at a start, when recovery has no free log sector for the last commit's copy (JNL-22);
- whenever the platform calls the journal's idle function, which checkpoints once the log or the index is more than half full. A platform that calls it between commands keeps checkpoints out of the commands themselves;
- never in the middle of a transaction.

A checkpoint erases one base sector per changed page, and the spares it writes into unless it erased them itself, so a command that triggers one is slower by tens of milliseconds on typical parts.

## 7. Recovery

**JNL-22 Recovery.** Opening the journal recovers it, before the HAL is handed to the VM (HAL-6). A platform opens the journal once at every start, such as when a secure partition initialises, whether or not the previous run ended cleanly: a power cut leaves no mark, so the journal can't tell, and on a clean start recovery finds nothing to repair. Nothing else runs recovery. Traps, aborts and security resets roll back in RAM, and leave the log consistent.

Recovery goes through these steps:
1. **Read every header.** A base sector with a valid page header for this layout holds a copy of a page, and a log sector with a valid log header for this layout is part of the log. Any other sector is *dirty*. A valid header for any other layout makes the journal fail (JNL-24).
2. **Decide what the region is.** If no sector has a valid header, the region is new, and the journal formats it (JNL-6). If no log sector is valid, and every valid page copy is as formatting writes it, version 1 with Applied number 0, a format was cut short, and the journal formats again. If no log sector is valid otherwise, the log was lost, and the journal fails (JNL-24).
3. **Pick each page.** Of a page's copies whose header and data CRC are right, recovery takes the one with the highest version among those with a valid second confirmation, or if there are none, among those with a valid first confirmation (JNL-7, JNL-20). On erase memory, it then erases every other copy of the page with a valid first confirmation, before anything else: no later start can then take a copy whose log segments a checkpoint may since have freed. Copies without a valid first confirmation count as spares, erased before they're next written on erase memory. **On overwrite memory,** recovery retires the copies with a valid first confirmation instead (JNL-32), and also every other copy of the page with a valid header and a version above the chosen one's, whether its first confirmation reads valid or not: a confirmation cut short may turn valid later. Two candidates with the same version, or none, make the journal fail (JNL-24). The page table gets each page's sector, version and Applied number. The base sector written last is the chosen copy with the highest Applied number, and among copies with the same one, which a single checkpoint writes, the one with the highest page number. After a format, that's the last page.
4. **Read the log.** Recovery reads every log sector with a valid header, in order of log sector number, each up to the first record that isn't valid (JNL-9).
   - **Copies:** a record after a retry record is a copy. If a valid record starts at the place the retry record names, and is the same record as the copy (JNL-9), the two count once, as the copy. A copy always names the original record, never an earlier copy, and if several copies name one original, only the newest counts. A retry record not followed by a valid record changes nothing.
   - **Commits:** a commit, or a self-committing segment, is *valid* when its segments are all there, without cancelled ones, and its count and records CRC match. The valid commits' segments are committed, and every other segment is dropped.
   - **The index:** committed segments go into it, pointing at the copy of any record written again, except those already applied to every page they change. Commits are taken in log order, and each drops the entries of earlier commits it covers, as during normal running (JNL-17), so the index rebuilt is the one the journal had before the restart.
5. **Make the last commit safe.** The power may have cut the program of the last valid commit, or self-committing segment, in the log, which then reads right now but maybe not later (JNL-3). It's sure to be complete only if another record follows it in its own sector, because that record's program started after it finished. A stop doesn't count, because recovery writes it, not the run that wrote the commit (JNL-33). Otherwise recovery copies it:
   - **where:** into a free log sector, opened as JNL-10 says, behind a retry record naming the original record. If the record being copied is itself a copy, made by an earlier start, it names that copy's original. While the original still reads valid, it holds the change too, so the sectors of earlier copies are released, and copies never pile up. A copy whose original doesn't read valid, such as one written after a failed read-back, is the only instance, and is never released;
   - **a copy that fails its read-back:** the sector it went into holds only that attempt, which nothing relied on, so it's released, and may be erased and tried again;
   - **the seal:** after the copy reads back, recovery writes a seal (JNL-9) behind it. At the next start the copy is followed by a record, so it isn't copied again. Starts after a clean shutdown therefore copy the last commit once, not every time;
   - **no free sector:** recovery first runs a checkpoint that folds every commit but that last one (JNL-19). That frees every sector except those holding the last commit, its segments and its copy, which T leaves room for (JNL-14).
6. **Start writing afresh.** Recovery never appends a record to a sector it found at the start, apart from a stop on overwrite memory, which only ends its log (JNL-33), because the last program in it may be the one the power cut, and a later start would stop reading the sector there. The next record goes to a fresh sector: the one the copy went into, if step 5 made one, or else a free one opened now. If a header or a copy made at a start fails its read-back, the next free sector is tried; if none is left, the journal reports `CL_FATAL`.
7. **Set the sequence number** (JNL-15).

Once the journal is open, the HAL sweeps its backend keys (JNL-26). The journal itself knows nothing about keys: to it, a key map is a partition like any other.

Recovery erases only sectors it's about to write, so a power cut during recovery is recovered from the same way on the next start. On overwrite memory it also writes what JNL-33 settles, and a write of that cut short is made again at the next start.
*Serves: HAL-6; TXN-13, RTF-10.*

**JNL-33 Settling what a cut left, on overwrite memory.** A line that a cut left may read differently at a later start (JNL-31). Recovery writes over everything such a line could change, so that whatever it decided at this start stays decided, and only then lets the applications run:
1. **Log sectors without a valid header** get a new one, with the next log sector number, as JNL-10 opens a sector, and are free. This comes after step 2, which decides what the region is, and before step 7 chooses the next sequence number. Without it, a header that a cut left could turn back into the old one at a later start, bringing back records of an earlier use whose sequence numbers may have been taken again since (JNL-15).
2. **Page copies** recovery doesn't take are retired, in step 3 (JNL-32), including those above the chosen one whose first confirmation doesn't read valid now.
3. **The end of each sector's log.** After step 4, every log sector whose log ends at a record that isn't valid, and isn't a stop, gets a stop at that place, if there's room for one, and it's read back. The record a cut tore, or one that failed its read-back, can then never turn valid and count at a later start. A sector whose new header a cut left reading valid, with no records after it, gets its stop right after the header, over the first line of its earlier use's first record, so the old header can't bring the old records back either (JNL-15). A sector whose log already ends in a stop, or at its end, is left as it is, so each use of a log sector costs at most one stop. Where a stop doesn't fit, no record can have been written either.

A cut during any of these writes leaves it to be made again at the next start. A write that fails its read-back is made once more, and if that fails too, the memory is failing and the journal reports `CL_FATAL`. None of these writes changes what the log holds, so their order among themselves doesn't matter, but they all come before step 5 writes a copy, and before anything runs.
*Serves: V-61; HAL-6; TXN-13, RTF-10.*

**JNL-23 Recovery's cost.** Recovery reads every header, the content of every copy of a page once for its CRC, and the log. That's a read and a CRC of every sector of the region, a few milliseconds for a few tens of kilobytes on typical parts. It also opens one log sector, so every start costs one erase, or on overwrite memory a header, and a stop in each log sector whose log ended since the last start (JNL-33), and a checkpoint now and then (JNL-27).

**JNL-24 Failing closed.** When recovery finds a formatted region it can't make consistent, such as a page with no valid copy, two confirmed copies of a page with the same version, no confirmed copy of a page, a log lost from a region whose pages show a checkpoint, or a header for another layout, it reports `CL_FATAL`, and the platform doesn't run the applications on it (TXN-13). It never formats a region whose pages show a checkpoint, because formatting would reset every counter and retry limit the applications keep. Moving data to a new layout, after a firmware update that adds an application, is the platform's job, and outside this design.
*Serves: TXN-13; PLT-12.*

## 8. What the journal guarantees

**JNL-25 The guarantees.** After any sequence of power cuts, at any points, and the recovery that follows each:
- every partition reads as the result of some prefix of the committed transactions and updates, in order, with each one wholly in or wholly out;
- a transaction or update whose commit returned `CL_OK` is in;
- a transaction that was aborted, or that got `CL_COMMIT_FAILED`, has nothing in;
- a transaction whose commit didn't return, because the power went, or that got `CL_FATAL`, is wholly in if its commit record is readable at the next start, and wholly out if not;
- the key maps follow the same rule, together with the data partitions, because they're partitions too.

That is HAL-17's atomic update, HAL-19's transaction and HAL-6's recovery.
*Serves: HAL-6, HAL-17, HAL-19; STA-11, TXN-13.*

## 9. Persistent keys

**JNL-26 The key map.** A backend such as PSA creates and destroys keys immediately, outside any transaction, so the HAL keeps persistent keys as HAL-24 suggests:
- **The map:** each application's key map partition has one 8-byte entry per persistent key it may hold: the application's key identifier (4 bytes), a backend slot (1), the key type (1), a flag that is 1 for a used entry (1) and a reserved byte. Any identifier can be used, 0 included.
- **Backend slots:** each application owns a range of backend key identifiers, twice as many as its persistent keys, so a transaction can replace every key before the old ones are destroyed.
- **Generate or import:** the HAL creates the backend key in a free slot, then writes the map entry, as an update that joins the open transaction or, outside one, commits on its own.
- **Delete:** the HAL clears the map entry. A backend key that the committed map names is destroyed only once that change has committed. A key that the open transaction created itself is destroyed at once, since nothing committed names it, so creating and deleting keys over and over in one transaction never runs out of slots.
- **The sweep:** after every commit that changed the map, after every rollback (an abort, `CL_COMMIT_FAILED` or `CL_TXN_CAPACITY`), and each time the journal has been opened, the HAL destroys every backend key in the application's range that the committed map doesn't name. That removes keys created by an aborted transaction, keys deleted by a committed one, and keys left behind by a power cut between the backend call and the commit.

The key material is the backend's. The map holds no material, only identifiers and types (HAL-21). Volatile and command keys are backend volatile keys, and never touch the journal.
*Serves: HAL-19, HAL-21 to HAL-24; BP-23, BP-24, PLT-33.*

## 10. Wear

**JNL-27 Wear.** The log sectors are used in turn: each new one is the next free sector going round the log area (JNL-10), so the ring keeps turning whenever the checkpoints come. A log sector is erased only when it's opened, so it's erased once per use. Between checkpoints the log takes about *L* − 1 − ⌈*T* / *u*⌉ sectors of records beyond the current one (JNL-29), and every start opens one more, with a copy of the last commit when one is needed (JNL-22, JNL-23). With *E* erase cycles per sector, the log lasts for about *E* × *L* × *u* bytes of records, less what starts cost. An application's wear is how many bytes of records its changes cost (JNL-12), against that figure.

The log wears fastest when checkpoints come because the log is full. *L* then sets its life: twice the log sectors, each erased half as often. When checkpoints come early instead, because the index fills first, a busy page is rewritten at every checkpoint while the log ring turns slowly, and the base area can wear out first. Sizing *N* with *L* keeps the log the place that wears (JNL-29). Sharing one pool of sectors between the log and the base area would spread the log's wear over the whole region, but this design keeps the two areas apart, for a simpler allocator and recovery.

A changed page costs one erase per checkpoint, of the sector it leaves. Pages nobody changes are never rewritten. The rotation through the spares is shared by every page (JNL-19). With *b* pages that change between every two checkpoints and *k* spares, the *b* erases of each checkpoint are spread over *b* + *k* sectors, so each of them is erased about *b* / (*b* + *k*) times per checkpoint. With one busy page, that's once every *k* + 1 checkpoints. The number of spares is the build's choice, not part of the format.

There's no static wear leveling: a page that never changes stays in its sector. Its sector wears little, which leaves endurance unused but doesn't shorten the device's life.

**On overwrite memory,** endurance is counted in writes per line, and every write counts for the whole line. A log sector's header is written once per use, and its records once each, with at most one stop. Lines past the end of a sector's log aren't written at all in that use, so a log that checkpoints come to before it's full wears less than one that fills. For log sectors, *E* in the formulas above is the endurance of a line. A copy of a page writes each line of its sector once, and retiring it writes the lines of its header and two confirmations once more, so those lines wear twice as fast as the rest: for base sectors, *E* is half the endurance of a line.

## 11. Sizing

**JNL-28 What a build chooses.** The journal fixes no sizes. Each build chooses them for its flash and its applications:

| Choice | Constraint |
|---|---|
| The memory: its kind, sector size, program unit, and erase value | The part's (JNL-1), except a sector's size on overwrite memory, which the build chooses: a whole number of lines. Smaller sectors there mean smaller pages, rewritten more cheaply, and more of them, each with its own header. A sector holds a page header and two confirmations, or a log header and more than one largest record, and is at most 64 KB, the range of a retry record's offset |
| The partitions and their sizes | One data partition per application, as large as its image's persistent size, and one key map per application, of 8 bytes per persistent key (JNL-4, JNL-26). A platform can keep records of its own after a key map, such as what is installed (VEX-43) |
| Log sectors *L* | At least 4 |
| Spares *k* | At least 1 |
| Staging buffer size *Z* | At least 1 byte and at most 65,535, the segment's length field. The largest record must leave room in a log sector: *R* < log sector payload, so that *u* > 0 |
| Transaction capacity *T* | At most (*L* − 3) × *u* (JNL-14). Enough for the largest transaction any of the applications makes, and an atomic capacity (JNL-29) that covers each image's largest atomic write |
| Index entries *N* | At least *A*. See below for how *N* relates to the log |
| The transaction's index allowance *A* | At most *N*, and at most 65,535, the commit's count field. Room for the most segments any one transaction of the applications writes |

**JNL-29 What follows from them.** With *S* the sector size and *U* the program unit, rounding up to *U* written as ⌈·⌉:

| Figure | Value |
|---|---|
| Page size | *S* − ⌈32⌉ − 2 × ⌈4⌉, less the header and the two confirmations |
| Pages *P* | The total size of the partitions, divided by the page size, rounded up |
| The region | *P* + *k* + *L* sectors |
| Log sector payload | *S* − ⌈16⌉ |
| Largest record *R* | ⌈20 + *Z*⌉ |
| What a log sector surely takes, *u* | Log sector payload − *R* |
| Free sectors a transaction needs | ⌈*T* / *u*⌉ + 1, one of them for a retry (JNL-14) |
| Sectors one transaction may fill | ⌈*T* / *u*⌉ + 2, with the one it starts in |
| The log between checkpoints | About *L* − 1 − ⌈*T* / *u*⌉ sectors of records beyond the current one, unless the index fills first |
| Atomic capacity | The largest update whose segments, of up to *Z* bytes each and written in order, and a commit, fit in *T*, with no more segments than *A*. It must be at least every included application's largest atomic write, or that application's image is refused at load (IMG-11) |
| Checkpoints | Before a transaction or an update, when fewer than ⌈*T* / *u*⌉ + 1 log sectors or fewer than *A* index entries are free; at recovery, when no log sector is free; and when the idle function finds the log or the index more than half full (JNL-21) |
| RAM | About 10 bytes per page for the page table, 20 bytes per index entry, *Z* for the staging buffer, a chunk buffer for checkpoints, and a few words of state |

**The transaction capacity and the log are sized together.** The larger *T* is, the more free sectors the journal keeps in reserve, and the sooner the next checkpoint comes: the log takes about *L* − 1 − ⌈*T* / *u*⌉ sectors of records between checkpoints. A *T* just large enough for the applications' largest transaction leaves the most of the log for ordinary changes.

**The index and the log are sized together too.** A checkpoint runs when either is nearly full, so the smaller one decides how often checkpoints come. The index holds *N* − *A* committed entries, after the allowance kept for the next transaction, but covered entries are dropped (JNL-17), so it fills with distinct ranges, not with writes. Applications that keep writing the same few ranges, such as counters, fill the log long before a small index. Applications that write many different ranges need *N* close to the number of records the log takes between checkpoints, or the log never fills, and its size buys nothing.

**At one extreme, *N* = *A*:** the index has room for one transaction and no more, so a checkpoint runs before almost every transaction, and every commit is folded into the pages before the next begins. That's the least RAM, but every commit then costs a sector erase for each page it changes. With *E* erase cycles per sector and *k* spares, a page that changes at every commit, if it's the only one, survives about *E* × (*k* + 1) commits. It suits builds that rarely write. **At the other,** a large *N* and a large log make checkpoints rare, and a page is rewritten only once for the many commits between them, at the cost of RAM and flash.

A larger log means fewer checkpoints, at the cost of flash. More spares spread busy pages' wear (JNL-27). A larger staging buffer means fewer, larger records, at the cost of RAM, but also a larger *R*, which leaves less of each log sector sure to be used. More index entries, beyond the allowance, mean fewer checkpoints, at the cost of RAM.

## 12. Testing

**JNL-30 Power cuts at every step.** The journal is tested on the host, over a simulated memory of either kind, which keeps its contents in RAM, enforces JNL-2, and can stop at any write or erase:
- **a model:** each test runs a random sequence of updates, transactions, aborts, cancelled updates, key changes and checkpoints, and checks every read against a model kept in memory;
- **every cut point:** each sequence is run again with the power cut at its first flash operation, then its second, and so on, until the end. After each cut, recovery runs, and the partitions must equal the model as it was either just before the cut transaction or just after it (JNL-25);
- **torn operations:** a cut program leaves its units old, new, partly written, or written but losing bits by a later start. A cut erase leaves them between old and erased, possibly losing more bits later, and possibly reading as fully erased. On overwrite memory, a cut write leaves each line it covers old, new or random, and changing at later starts, back and forth (JNL-31). Each cut point is also run with its lines scripted: old at the next start and new from the one after, new then old, and random then new. After every recovery that follows a cut, two clean starts come at once, before a checkpoint can fold away what a line that changed would bring back, and the partitions must not change. Unstable units must read right at one start and wrong at a later one, for page headers, confirmations, log headers, retry records and the last record of the log, so that nothing recovery keeps relies on them;
- **failed read-backs:** a program that reads back wrong, for each kind of record, once and twice, the bad copy staying wrong or losing more bits by a later start. A retried record must count once, a failed segment must leave its transaction out, and a failed commit must come out all or nothing;
- **restarts without writes:** many clean starts in a row must not use up the log;
- **cuts during recovery:** some runs cut the power again while recovery opens a log sector, copies the last commit, or runs a checkpoint, many times in a row, and recover once more. Recovery must end, and the number of sectors it uses must stay bounded;
- **failing closed:** corrupting a page, losing the log of a region whose pages show a checkpoint, or presenting another layout, must make recovery fail, not format.

The C module backs the host HAL too, over a flash simulator of its own, so that the scenario corpus and the example checks run over the journal, and the `interrupt` step is a real power cut in the simulator.

## 13. The interface

The module is this folder, in C11 like the VM, with no heap and no global state. It needs nothing of the VM's. `cl_journal.h` is its interface, and `sources.cmake` lists its source files, for every build. They share `journal_internal.h`:

| File | What it has |
|---|---|
| `cl_journal.c` | The public calls |
| `journal_flash.c` | The access to the flash |
| `journal_record.c` | The headers and records as bytes |
| `journal_layout.c` | What follows from the flash and the layout |
| `journal_log.c` | The log: its free sectors, and appending records |
| `journal_index.c` | The index of what the pages don't have yet |
| `journal_checkpoint.c` | Writing pages: checkpoints, and formatting a new region |
| `journal_recovery.c` | Recovery: what is in the region, and which copy of each page counts |
| `journal_replay.c` | Reading the log at a start |

`journal_view.c`, with `journal_view.h`, isn't in that list. It's for tools that show the journal: it reads the sectors' states and the log's records, without their data, and changes nothing. A build that wants it adds it. `tests/journal_reader.py` reads the same from a dump of the flash, and shares no code with it.

Every table has a fixed maximum, which a build may lower. In outline:

```c
typedef struct {
	uint32_t sector_size;
	uint32_t sector_count;
	uint32_t program_unit;
	uint8_t kind; /* CL_ERASE_MEMORY or CL_OVERWRITE_MEMORY */
	uint8_t erase_value;
	/* Each returns 0, or anything else if the device stopped. */
	int (*read)(void *ctx, uint32_t address, uint8_t *dst, uint32_t length);
	int (*program)(void *ctx, uint32_t address, const uint8_t *src, uint32_t length);
	int (*erase)(void *ctx, uint32_t sector); /* NULL on overwrite memory */
	void *ctx;
} cl_flash;

/* What a build chooses (JNL-28). */
typedef struct {
	uint32_t partition_count;
	uint32_t partition_sizes[CL_JOURNAL_MAX_PARTS];
	uint32_t log_sectors;
	uint32_t spares;
	uint32_t staging_size;
	uint32_t index_entries;
	uint32_t allowance;
	uint32_t capacity;
} cl_journal_layout;

cl_journal_status cl_journal_open(cl_journal *journal, const cl_flash *flash, const cl_journal_layout *layout);
cl_journal_status cl_journal_read(cl_journal *journal, uint32_t partition, uint32_t offset, uint8_t *dst, uint32_t length);
cl_journal_status cl_journal_update_begin(cl_journal *journal, uint32_t partition, uint32_t offset, uint32_t length);
cl_journal_status cl_journal_update_write(cl_journal *journal, uint32_t offset, const uint8_t *src, uint32_t length);
cl_journal_status cl_journal_update_end(cl_journal *journal);
cl_journal_status cl_journal_update_abort(cl_journal *journal);
cl_journal_status cl_journal_txn_begin(cl_journal *journal);
cl_journal_status cl_journal_txn_commit(cl_journal *journal);
cl_journal_status cl_journal_txn_abort(cl_journal *journal);
cl_journal_status cl_journal_checkpoint(cl_journal *journal);
cl_journal_status cl_journal_idle(cl_journal *journal);
```

`cl_journal_open` recovers the journal, or formats a new region. The statuses are `OK`, `TXN_CAPACITY`, `COMMIT_FAILED` and `FATAL`, which a HAL maps to `CL_TXN_CAPACITY`, `CL_COMMIT_FAILED` and `CL_FATAL`. A flash call that reports the device stopped makes the journal stop too, with `FATAL`.

Recovery reads the log in a single pass. It gathers the segments of a transaction in the index, as open entries, until it reads the commit, and keeps for each log sector the range of tags of its records, which decides whether the sector is free (JNL-8). It never holds the whole log in RAM, and has no tables of its own on the stack.

`src/cardlang/journal/journal.py` is the same journal in Python, the working model it was ported from. `tests/journal_check.py` checks both the same way, and on every layout and sequence it tries, they make the same flash operations, which `--trace` shows as a hash.

A HAL binds each application's `cl_hal` to its two partitions and serves HAL-15 to HAL-20 from these calls.

## 14. The HAL requirements, mapped

| Requirement | Where the journal meets it |
|---|---|
| HAL-5 One context per application | Each application's own data partition and key map (JNL-4); its own backend key range (JNL-26) |
| HAL-6 Recovery comes first | `cl_journal_open` recovers (JNL-22), and fails closed when it can't (JNL-24) |
| HAL-15 A byte-addressed partition | The partitions of the layout (JNL-4), all zero when new (JNL-6) |
| HAL-16 Reading, read-your-writes, constant time | The overlay of committed and pending segments (JNL-17, JNL-18) |
| HAL-17 Atomic updates | Segments and a self-committing record or a commit (JNL-11, JNL-12); the atomic capacity (JNL-14) |
| HAL-18 Copies | Chunks read and written into one open update, which reads leave out (JNL-18) |
| HAL-19 Transactions | Tagged segments, cancels and the commit record (JNL-13); the capacity (JNL-14); `CL_COMMIT_FAILED` (JNL-16) |
| HAL-20 An open update is invisible | Open segments are left out of reads (JNL-18) |
| HAL-21 to HAL-24 Persistent keys | The key map and the sweep (JNL-26) |

## 15. Limits

- **Power loss, not attacks.** The CRCs detect torn and failed writes, not deliberate changes. The region's protection is that only the journal's partition can reach it. The contents are not encrypted: application data and the key map are stored as they are, and key material is the backend's.
- **Large sectors.** Parts whose sectors are 128 KB, as on some high-end microcontrollers, would need a spare that size for every page rewrite. They need a different geometry, which this design doesn't cover.
- **Large program units.** A part that programs 512 bytes at a time spends at least 512 bytes of log on every record. The design works, but the log fills quickly.
- **Overwrite memory that disturbs its neighbours.** The model of JNL-31 has a cut write change only the lines it covers. Memory whose cut writes can disturb other lines needs a wider model.
- **Losing the whole log before the first checkpoint.** Until the first checkpoint, every change is in the log alone, and the pages are as formatting left them. A flash fault that destroyed every log header then would look like a format cut short, and the region would be formatted again (JNL-22). A power cut can't cause it, because old log sectors are erased only when they're reused, long after a newer header exists.
- **One layout.** Adding or resizing an application needs the data moved to a new layout, which is outside this design (JNL-24).
