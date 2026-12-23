"""The C storage journal (ports/journal/), with the interface of the Python model in journal.py, through cffi.

The C journal reads, programs and erases through callbacks into the Python memory simulators (flash.py), so
tests/journal_check.py checks it exactly as it checks the model: `--journal c`. A power cut inside a callback stops
the C journal, which returns CL_JOURNAL_FATAL, and this wrapper raises the PowerCut instead. It needs the C VM's
shared library built (ports/host/README.md), which carries the journal.
"""
from cffi import FFI
from cardlang.journal.flash import PowerCut
from cardlang.journal.journal import Fatal, OK, TXN_CAPACITY, COMMIT_FAILED, OVERWRITE

MAX_PARTS = 16                                           # CL_JOURNAL_MAX_PARTS in cl_journal.h
CDEF = """
typedef struct {
    uint32_t sector_size, sector_count, program_unit;
    uint8_t kind, erase_value;
    int (*read)(void *ctx, uint32_t addr, uint8_t *dst, uint32_t n);
    int (*program)(void *ctx, uint32_t addr, const uint8_t *src, uint32_t n);
    int (*erase)(void *ctx, uint32_t sector);
    void *ctx;
} cl_flash;
typedef struct {
    uint32_t partition_count;
    uint32_t partition_sizes[16];
    uint32_t log_sectors, spares, staging_size, index_entries, allowance, capacity;
} cl_journal_layout;
uint32_t cvmj_size(void);
int cvmj_open(void *j, const cl_flash *f, const cl_journal_layout *l);
int cvmj_read(void *j, uint32_t part, uint32_t off, uint8_t *dst, uint32_t n);
int cvmj_update_begin(void *j, uint32_t part, uint32_t off, uint32_t n);
int cvmj_update_write(void *j, uint32_t off, const uint8_t *src, uint32_t n);
int cvmj_update_end(void *j);
int cvmj_update_abort(void *j);
int cvmj_txn_begin(void *j);
int cvmj_txn_commit(void *j);
int cvmj_txn_abort(void *j);
int cvmj_checkpoint(void *j);
int cvmj_idle(void *j);
uint32_t cvmj_atomic_capacity(const void *j);
"""
ffi = FFI()
ffi.cdef(CDEF)
_LIB = []
STATUS = {0: OK, 1: TXN_CAPACITY, 2: COMMIT_FAILED}

def lib():
    if not _LIB:
        from cardlang.harness import cvm_backend
        path = cvm_backend.library_path()
        if path is None:
            raise cvm_backend.NotBuilt("the C VM's shared library isn't built: " + cvm_backend.BUILD_HINT)
        _LIB.append(ffi.dlopen(str(path)))
    return _LIB[0]

class CJournal:
    """The C journal over a Python Flash, with the methods of journal.Journal."""
    def __init__(self, flash, layout):
        self.f, self.lay, self.L = flash, layout, lib()
        self.error = None
        self.mem = ffi.new("uint8_t[]", self.L.cvmj_size())
        self.j = ffi.cast("void *", self.mem)
        self.callbacks = (ffi.callback("int(void *, uint32_t, uint8_t *, uint32_t)", self._read),
                          ffi.callback("int(void *, uint32_t, const uint8_t *, uint32_t)", self._program),
                          ffi.callback("int(void *, uint32_t)", self._erase))
        overwrite = layout.kind == OVERWRITE
        self.flash = ffi.new("cl_flash *", dict(sector_size=layout.S, sector_count=layout.sectors, program_unit=layout.U,
                                                 kind=1 if overwrite else 0, erase_value=layout.E, read=self.callbacks[0],
                                                 program=self.callbacks[1],
                                                 erase=ffi.NULL if overwrite else self.callbacks[2], ctx=ffi.NULL))
        sizes = list(layout.parts) + [0] * (MAX_PARTS - len(layout.parts))
        self.layout = ffi.new("cl_journal_layout *", dict(
            partition_count=len(layout.parts), partition_sizes=sizes, log_sectors=layout.L, spares=layout.k, staging_size=layout.Z,
            index_entries=layout.N, allowance=layout.A, capacity=layout.T))
        self._call(self.L.cvmj_open(self.j, self.flash, self.layout))
        assert self.L.cvmj_atomic_capacity(self.j) == layout.atomic, "the C and Python layouts disagree"

    # ---- the callbacks: an exception can't cross C, so it's kept and raised once C returns
    def _guard(self, fn):
        if self.error is not None:
            return 1
        try:
            fn()
            return 0
        except BaseException as e:
            self.error = e
            return 1

    def _read(self, ctx, addr, dst, n):
        def go():
            ffi.memmove(dst, self.f.read(addr, n), n)
        return self._guard(go)

    def _program(self, ctx, addr, src, n):
        return self._guard(lambda: self.f.program(addr, bytes(ffi.buffer(src, n))))

    def _erase(self, ctx, sector):
        return self._guard(lambda: self.f.erase(sector))

    def _call(self, status):
        if self.error is not None:
            e, self.error = self.error, None
            raise e
        if status == 3:
            raise Fatal("the C journal stopped")
        return STATUS[status]

    # ---- the interface of journal.Journal
    def read(self, part, off, n):
        buf = ffi.new("uint8_t[]", max(n, 1))
        self._call(self.L.cvmj_read(self.j, part, off, buf, n))
        return bytes(ffi.buffer(buf, n))

    def update_begin(self, part, off, n): return self._call(self.L.cvmj_update_begin(self.j, part, off, n))
    def update_write(self, off, data): return self._call(self.L.cvmj_update_write(self.j, off, data, len(data)))
    def update_end(self): return self._call(self.L.cvmj_update_end(self.j))
    def update_abort(self): return self._call(self.L.cvmj_update_abort(self.j))
    def txn_begin(self): return self._call(self.L.cvmj_txn_begin(self.j))
    def txn_commit(self): return self._call(self.L.cvmj_txn_commit(self.j))
    def txn_abort(self): return self._call(self.L.cvmj_txn_abort(self.j))
    def checkpoint(self): return self._call(self.L.cvmj_checkpoint(self.j))
    def idle(self): return self._call(self.L.cvmj_idle(self.j))
