"""The host side of the TF-M bridge (vm/tfm/): QEMU's MPS2 AN521 running TF-M with the CARDLANG partition, and the
frames of vm/tfm/include/cardlang_tfm.h over its UART.

Standard library only. QEMU's UART is its standard input and output, where TF-M's boot log comes first; frames open
with two magic bytes, so everything else is skipped.
"""
import os
import queue
import struct
import subprocess
import threading

MAGIC = b"\xC1\x1A"
READY = b"ready"
PING = 0
HELLO = b"CardLang partition: "
QEMU_ADDR = 0x10080000                   # the primary slot, where BL2 finds the signed image
FLASH_ADDR = 0x1030B000                  # CARDLANG_FLASH's region on AN521: after the platform's NV counters
FLASH_SIZE = 32 * 4096


class BridgeError(Exception):
    pass


class Bridge:
    """QEMU with TF-M and the bridge, from bl2.axf and tfm_s_ns_signed.bin."""

    def __init__(self, bl2, image, qemu="qemu-system-arm", timeout=60.0, flash=None):
        """flash, if given, is a file with the contents of CARDLANG_FLASH's region. Otherwise it reads as zero."""
        self.timeout = timeout
        self.log = bytearray()               # everything QEMU wrote that wasn't a frame
        self.proc = subprocess.Popen(
            [qemu, "-M", "mps2-an521", "-kernel", os.fspath(bl2),
             "-device", f"loader,file={os.fspath(image)},addr={QEMU_ADDR:#x}",
             *(["-device", f"loader,file={os.fspath(flash)},addr={FLASH_ADDR:#x},force-raw=on"] if flash else []),
             "-display", "none", "-monitor", "none", "-serial", "stdio"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.bytes = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()
        status, payload, _ = self._frame()
        if status != 0 or payload != READY:
            raise BridgeError(f"the bridge didn't start: status {status}, {payload!r}")

    def _pump(self):
        while True:
            b = self.proc.stdout.read1(4096)
            if not b:
                self.bytes.put(None)
                return
            for x in b:
                self.bytes.put(x)

    def _byte(self):
        try:
            b = self.bytes.get(timeout=self.timeout)
        except queue.Empty:
            raise BridgeError("no answer from QEMU; its output so far:\n" + self.log.decode(errors="replace")) from None
        if b is None:
            raise BridgeError("QEMU stopped; its output:\n" + self.log.decode(errors="replace"))
        return b

    def _read(self, n):
        return bytes(self._byte() for _ in range(n))

    def _frame(self):
        prev = None
        while True:
            b = self._byte()
            if prev == MAGIC[0] and b == MAGIC[1]:
                break
            if prev is not None:
                self.log.append(prev)
            prev = b
        status, n, m = struct.unpack(">iHB", self._read(7))
        return status, self._read(n), self._read(m)

    def call_full(self, op, request=b""):
        """One call to the partition: (the psa_status_t, the response, the VM's result)."""
        self.proc.stdin.write(MAGIC + struct.pack(">BH", op, len(request)) + request)
        self.proc.stdin.flush()
        return self._frame()

    def call(self, op, request=b""):
        """One call to the partition: (the psa_status_t, the response)."""
        status, response, _ = self.call_full(op, request)
        return status, response

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


# ------------------------------------------------------------------ the applets (vm/tfm/include/cardlang_tfm.h)
INSTALL, SESSION_START, SESSION_END, RESET, COMMAND, SELECT, DESELECT, APPLETS, SEED, INTERRUPT, BUDGET, LOAD, START = \
    range(2, 15)
STACK = 15
LOAD_CHUNK = 1024
LOAD_STATUS = ["OK", "FORMAT", "PROFILE", "LAYOUT", "AREAS", "STORAGE", "ATOMIC", "NATIVE"]
RESULT_OK, RESULT_ERR, RESULT_TRAP, RESULT_NONE, RESULT_MISUSE = range(5)
TRAPS = {1: "OVERFLOW", 2: "UNDERFLOW", 3: "DIV-ZERO", 4: "NEGATION", 5: "SHIFT", 6: "BOUNDS", 7: "RESPONSE-COUNT",
         8: "TXN-CAPACITY", 9: "COMMIT", 10: "NESTED-TXN", 11: "EXHAUSTED", 12: "VM"}
RAW = 2


def applets(bridge):
    """The applets built into the firmware: a list of (name, binding, SHA-256 of the image)."""
    status, out = bridge.call(APPLETS)
    if status != 0:
        raise BridgeError(f"the applet list: status {status}")
    found, i = [], 0
    while i < len(out):
        binding, sha, n = out[i], out[i + 1:i + 33], out[i + 33]
        found.append((out[i + 34:i + 34 + n].decode(), binding, sha))
        i += 34 + n
    return found


def load(bridge, image):
    """Load an image into the partition's RAM and start it, on new storage, as its only applet (a test build)."""
    for off in range(0, len(image), LOAD_CHUNK):
        status, _ = bridge.call(LOAD, struct.pack("<I", off) + image[off:off + LOAD_CHUNK])
        if status != 0:
            raise BridgeError(f"loading the image: status {status}")
    status, out = bridge.call(START, struct.pack("<I", len(image)))
    if status != 0:
        raise BridgeError(f"starting the image: status {status}")
    if out[0] != 0:
        raise BridgeError("cl_vm_load failed: " + (LOAD_STATUS[out[0]] if out[0] < len(LOAD_STATUS) else "no room"))


class TfmCard:
    """An applet in the CARDLANG partition, with the card interface of src/cardlang/harness/README.md. With
    loaded=True, the image is loaded into the partition's RAM. Otherwise the applet is the one built from exactly this
    image: the firmware must hold it (vm/tfm/build.sh, CARDLANG_TFM_IMAGES)."""

    def __init__(self, bridge, image, loaded=False):
        import hashlib
        self.bridge = bridge
        if loaded:
            load(bridge, image)
            self.index, self.binding = 0, image[7]
            return
        sha = hashlib.sha256(image).digest()
        table = applets(bridge)
        match = [i for i, (_, _, s) in enumerate(table) if s == sha]
        if not match:
            raise BridgeError("the firmware doesn't hold this image; it holds " + ", ".join(t[0] for t in table))
        self.index, self.binding = match[0], table[match[0]][1]

    def _call(self, op, payload=b""):
        status, response, result = self.bridge.call_full(op, bytes([self.index]) + bytes(payload))
        if status != 0:
            raise BridgeError(f"call {op}: status {status}")
        return response, result

    def _outcome(self, response, result):
        from cardlang.platform.errors import CARD_ERROR_CODES
        kind, category, code = result[0], result[1], int.from_bytes(result[2:4], "little")
        if kind == RESULT_OK:
            data = response[3:] if self.binding == RAW else response[:-2]
            return ("ok", list(data))
        if kind == RESULT_ERR:
            if category == 1:
                return ("err", "app", code)
            return ("err", "platform", {v: k for k, v in CARD_ERROR_CODES.items()}[code])
        if kind == RESULT_TRAP:
            return ("trap", TRAPS.get(code))
        if kind == RESULT_NONE:
            return ("none",)
        raise RuntimeError("an entry called in the wrong lifecycle state")

    def install(self): return self._outcome(*self._call(INSTALL))
    def session_start(self): return self._outcome(*self._call(SESSION_START))
    def session_end(self): self._call(SESSION_END)
    def reset(self): self._call(RESET)
    def deselect(self): self._call(DESELECT)
    def select(self): return self._outcome(*self._call(SELECT))
    def seed(self, data): self._call(SEED, bytes(data))
    def interrupt_next_commit(self, n=1): self._call(INTERRUPT, struct.pack("<I", n))
    def budget_used(self): return struct.unpack("<I", self._call(BUDGET)[0])[0]

    def command(self, request, capacity):
        return self._outcome(*self._call(COMMAND, struct.pack("<H", capacity) + bytes(request)))


# ------------------------------------------------------------------ the harness backend `tfm`
def build_tree():
    """The build folder of vm/tfm/build.sh: CARDLANG_TFM_BUILD, or vm/tfm/build."""
    import pathlib
    from cardlang import layout
    root = layout.at().root
    return root / pathlib.Path(os.environ.get("CARDLANG_TFM_BUILD") or "vm/tfm/build").expanduser()


def build(files, binding):
    """A card for a program: its image loaded into a newly started QEMU, which stops when the card goes away."""
    import weakref
    from cardlang.compiler import compiler
    image = compiler.compile_files(files, binding, debug=False).image
    tree = build_tree()
    bl2, firmware = tree / "spe" / "bin" / "bl2.axf", tree / "ns" / "bin" / "tfm_s_ns_signed.bin"
    if not (bl2.exists() and firmware.exists()):
        raise SystemExit(f"TF-M with the CARDLANG partition is not built in {tree}: see vm/tfm/README.md")
    bridge = Bridge(bl2, firmware, qemu=os.environ.get("CARDLANG_QEMU", "qemu-system-arm"))
    try:
        card = TfmCard(bridge, image, loaded=True)
    except BaseException:
        bridge.close()
        raise
    weakref.finalize(card, _finish, bridge, os.environ.get("CARDLANG_TFM_STACK_LOG"))
    return card


def _finish(bridge, log):
    """Stop a card's QEMU. If CARDLANG_TFM_STACK_LOG names a file, the most stack the partition used goes into it."""
    try:
        if log:
            status, out = bridge.call(STACK)
            if status == 0:
                with open(log, "a", encoding="ascii") as f:
                    f.write("%d %d\n" % struct.unpack("<II", out))
    finally:
        bridge.close()
