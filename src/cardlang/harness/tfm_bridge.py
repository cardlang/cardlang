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


class BridgeError(Exception):
    pass


class Bridge:
    """QEMU with TF-M and the bridge, from bl2.axf and tfm_s_ns_signed.bin."""

    def __init__(self, bl2, image, qemu="qemu-system-arm", timeout=60.0):
        self.timeout = timeout
        self.log = bytearray()               # everything QEMU wrote that wasn't a frame
        self.proc = subprocess.Popen(
            [qemu, "-M", "mps2-an521", "-kernel", os.fspath(bl2),
             "-device", f"loader,file={os.fspath(image)},addr={QEMU_ADDR:#x}",
             "-display", "none", "-monitor", "none", "-serial", "stdio"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.bytes = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()
        status, payload = self._frame()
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
        status, n = struct.unpack(">iH", self._read(6))
        return status, self._read(n)

    def call(self, op, request=b""):
        """One call to the partition: (the psa_status_t, the response)."""
        self.proc.stdin.write(MAGIC + struct.pack(">BH", op, len(request)) + request)
        self.proc.stdin.flush()
        return self._frame()

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
