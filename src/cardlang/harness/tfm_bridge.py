"""The host side of the TF-M bridge (ports/tfm/): TF-M with the CARDLANG partition, on QEMU's MPS2 AN521 or on a board, and
the frames of ports/tfm/include/cardlang_tfm.h over its UART.

The bridge is reached one of three ways:
- **QEMU, through its standard input and output** (the default), where its UART is. Standard library only.
- **QEMU, through a serial port:** with CARDLANG_TFM_TRANSPORT=serial, QEMU's UART is a TCP port, read and written
  through pyserial as a board's serial port is. That's the path a board takes, checked on QEMU.
- **A board:** CARDLANG_TFM_PORT names its serial port (COM5, /dev/ttyACM0), at CARDLANG_TFM_BAUD bauds, 115200 by
  default, and CARDLANG_TFM_RESET the command that restarts it, such as its debug probe's. The firmware is on the board
  already, and its storage stays as it is from one start to the next, where each start of QEMU is a new device. A check
  that needs a new device, or gives a flash file, has the board made one by CARDLANG_TFM_NEW_DEVICE: a command given the
  build folder, the firmware of which it writes on a blank board, then the flash file if there is one, which it writes
  over CARDLANG_FLASH's region (ports/tfm/boards/nrf54l15-connectkit/new_device.py).

TF-M's boot log comes first on the UART; frames open with two magic bytes, so everything else is skipped.
"""
import json
import os
import queue
import shlex
import socket
import struct
import subprocess
import threading
import time
from pathlib import Path

MAGIC = b"\xC1\x1A"
READY = b"ready"
PING = 0
HELLO = b"CardLang partition: "
QEMU_ADDR = 0x10080000                   # the primary slot, where BL2 finds the signed image
FLASH_ADDR = 0x1030B000                  # CARDLANG_FLASH's region on AN521: after the platform's NV counters
FLASH_SIZE = 32 * 4096
SERIAL_POLL = 0.2                        # seconds a serial read waits for a first byte
MAX_REQUEST = 3072 + 8                   # the bridge's request buffer: CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM
HEAD_PAUSE = 0.005                       # seconds between a request's head and its bytes, on a board
BOARD_PIECE = 256                        # bytes written to a board at a time, at the pace of its UART
BOARD_STARTS = 3                         # restarts of a board that sends no ready frame, before giving up
BOARD_READY = 10.0                       # seconds a board has to send its ready frame after a restart
DEFAULT_BAUD = 115200


class BridgeError(Exception):
    pass


class Restarted(BridgeError):
    """The device restarted in place of an answer: the partition does that after a fatal failure."""


class Bridge:
    """TF-M and the bridge: on QEMU, from bl2.axf and tfm_s_ns_signed.bin, or on a board (the module's docstring)."""

    def __init__(self, bl2, image, qemu="qemu-system-arm", timeout=60.0, flash=None, new_device=False):
        """flash, if given, is a file with the contents of CARDLANG_FLASH's region. Otherwise it reads as zero. On a
        board, new_device or a flash file makes it a new device first; on QEMU, every start is one."""
        self.timeout = timeout
        self.log = bytearray()               # everything the UART carried that wasn't a frame
        self.bytes = queue.Queue()
        self.proc = self.port = self.qmp = self.control = None
        self.reset = None
        self.baud = DEFAULT_BAUD
        self.pump = None
        self.closing = False
        try:
            board = os.environ.get("CARDLANG_TFM_PORT")
            if board:
                self._open_board(board)
                if new_device or flash:
                    self._new_board(Path(image).parents[2], flash)
                self._start_board()
            else:
                self._start_qemu(bl2, image, qemu, flash, os.environ.get("CARDLANG_TFM_TRANSPORT") == "serial")
                self._ready()
        except BaseException:
            self.close()
            raise

    # ---- starting
    def _start_qemu(self, bl2, image, qemu, flash, serial):
        control = socket.create_server(("127.0.0.1", 0))       # QEMU connects to it, for restart()
        if serial:
            with socket.create_server(("127.0.0.1", 0)) as free:
                uart = free.getsockname()[1]
            uart_option = f"tcp:127.0.0.1:{uart},server=on,wait=on"
        else:
            uart_option = "stdio"
        pipe = subprocess.DEVNULL if serial else subprocess.PIPE
        self.proc = subprocess.Popen(
            [qemu, "-M", "mps2-an521", "-kernel", os.fspath(bl2),
             "-device", f"loader,file={os.fspath(image)},addr={QEMU_ADDR:#x}",
             *(["-device", f"loader,file={os.fspath(flash)},addr={FLASH_ADDR:#x},force-raw=on"] if flash else []),
             "-display", "none", "-monitor", "none", "-serial", uart_option,
             "-qmp", f"tcp:127.0.0.1:{control.getsockname()[1]}"],
            stdin=pipe, stdout=pipe, stderr=subprocess.DEVNULL)
        if serial:                            # QEMU waits for the UART's connection before it runs
            self._open_serial(f"socket://127.0.0.1:{uart}", DEFAULT_BAUD)
        else:
            threading.Thread(target=self._pump_pipe, daemon=True).start()
        with control:
            control.settimeout(self.timeout)
            self.control = control.accept()[0]
        self.control.settimeout(self.timeout)
        self.qmp = self.control.makefile("rw", encoding="utf-8", newline="\n")
        self.qmp.readline()                  # QEMU's greeting
        self._command("qmp_capabilities")

    def _open_board(self, port):
        self.reset = os.environ.get("CARDLANG_TFM_RESET")
        if not self.reset:
            raise BridgeError("CARDLANG_TFM_RESET must name the command that restarts the board")
        self._open_serial(port, int(os.environ.get("CARDLANG_TFM_BAUD") or DEFAULT_BAUD))

    def _open_serial(self, url, baud):
        import serial
        deadline = time.monotonic() + self.timeout
        while True:
            try:
                self.port = serial.serial_for_url(url, baudrate=baud, timeout=SERIAL_POLL)
                break
            except (serial.SerialException, OSError):
                if time.monotonic() > deadline:
                    raise BridgeError(f"can't open the serial port {url}") from None
                time.sleep(0.05)
        self.baud = baud
        self.pump = threading.Thread(target=self._pump_serial, daemon=True)
        self.pump.start()

    def _new_board(self, build, flash):
        """Makes the board a new device, with the firmware of a build folder, and the flash file if there is one."""
        command = os.environ.get("CARDLANG_TFM_NEW_DEVICE")
        if not command:
            raise BridgeError("this check needs a new device: CARDLANG_TFM_NEW_DEVICE must name the command that makes one")
        args = shlex.split(command) + [str(build)] + ([str(flash)] if flash else [])
        if subprocess.run(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode != 0:
            raise BridgeError(f"the command that makes a new device failed: {' '.join(args)}")
        time.sleep(SERIAL_POLL * 2)          # what the firmware said while it was being written isn't this start's
        while not self.bytes.empty():
            self.bytes.get_nowait()
        self.log.clear()

    def _reset_board(self):
        if subprocess.run(shlex.split(self.reset), stdout=subprocess.DEVNULL).returncode != 0:
            raise BridgeError(f"the board's restart command failed: {self.reset}")

    def _start_board(self):
        """Restarts the board, the port being open so that the bridge's first frame is read, not missed. A board's USB
        serial port sometimes passes nothing on after a restart (the nRF54L15 Connect Kit's, now and then): then it's
        restarted again."""
        timeout = self.timeout
        try:
            for attempt in range(BOARD_STARTS):
                self._reset_board()
                self.timeout = BOARD_READY if attempt + 1 < BOARD_STARTS else timeout
                try:
                    self._ready()
                    return
                except BridgeError as e:
                    if attempt + 1 == BOARD_STARTS or not str(e).startswith("no answer"):
                        raise
        finally:
            self.timeout = timeout

    # ---- QEMU's control
    def _command(self, name):
        """One command of QEMU's own protocol (QMP). Events that come before its answer are skipped."""
        self.qmp.write(json.dumps({"execute": name}) + "\n")
        self.qmp.flush()
        while True:
            line = self.qmp.readline()
            if not line:
                raise BridgeError(f"QEMU closed its control connection at {name}")
            answer = json.loads(line)
            if "error" in answer:
                raise BridgeError(f"QEMU refused {name}: {answer['error']}")
            if "return" in answer:
                return

    def _ready(self):
        status, payload, _ = self._frame()
        if status != 0 or payload != READY:
            raise BridgeError(f"the bridge didn't start: status {status}, {payload!r}")

    def restart(self):
        """Restart the device and wait for the bridge. On QEMU, the flash, which QEMU keeps in memory, stays as it is,
        unless it was given as a file: QEMU writes that file again at each reset."""
        if self.reset:
            self._start_board()
        else:
            self._command("system_reset")
            self._ready()

    # ---- the UART
    def _pump_pipe(self):
        while True:
            b = self.proc.stdout.read1(4096)
            if not b:
                self.bytes.put(None)
                return
            for x in b:
                self.bytes.put(x)

    def _pump_serial(self):
        import serial
        while not self.closing:
            try:
                b = self.port.read(self.port.in_waiting or 1)
            except (serial.SerialException, OSError, TypeError, AttributeError):
                self.bytes.put(None)         # closed, or the other end went away
                return
            if not b and self.proc is not None and self.proc.poll() is not None:
                self.bytes.put(None)
                return
            for x in b:
                self.bytes.put(x)
        self.bytes.put(None)

    def _write(self, data):
        if self.reset is not None:
            # A board's USB serial port may buffer only a little of what goes to its UART, and with no flow control
            # it drops the rest (the nRF54L15 Connect Kit's, about 512 bytes): so a board gets it at the UART's pace.
            for start in range(0, len(data), BOARD_PIECE):
                piece = data[start:start + BOARD_PIECE]
                self.port.write(piece)
                self.port.flush()
                if start + BOARD_PIECE < len(data):
                    time.sleep(len(piece) * 10 * 1.2 / self.baud)
        elif self.port is not None:
            self.port.write(data)
            self.port.flush()
        else:
            self.proc.stdin.write(data)
            self.proc.stdin.flush()

    def _byte(self):
        try:
            b = self.bytes.get(timeout=self.timeout)
        except queue.Empty:
            raise BridgeError("no answer from the bridge; the UART so far:\n" + self.log.decode(errors="replace")) from None
        if b is None:
            raise BridgeError("the UART closed; what it carried:\n" + self.log.decode(errors="replace"))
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
        if len(request) > MAX_REQUEST:
            raise BridgeError(f"a request of {len(request)} bytes; the bridge takes {MAX_REQUEST}")
        self._write(MAGIC + struct.pack(">BH", op, len(request)))
        if request:
            if self.reset is not None:
                # A board's UART loses what arrives before the bridge asks for the request (bridge.c): the head must
                # be there, and read, first.
                time.sleep(HEAD_PAUSE)
            self._write(request)
        answer = self._frame()
        if answer == (0, READY, b""):        # no call answers this
            raise Restarted(f"the device restarted during call {op}")
        return answer

    def call(self, op, request=b""):
        """One call to the partition: (the psa_status_t, the response)."""
        status, response, _ = self.call_full(op, request)
        return status, response

    def close(self):
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.kill()
            self.proc.wait()
        if self.port is not None:
            # The reader stops first: closing a port while it reads crashes pyserial on Windows.
            self.closing = True
            if self.pump is not None:
                self.pump.join(SERIAL_POLL * 5)
            self.port.close()
        if self.qmp is not None:
            self.qmp.close()
        if self.control is not None:
            self.control.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


# ------------------------------------------------------------------ the applets (ports/tfm/include/cardlang_tfm.h)
INSTALL, SESSION_START, SESSION_END, RESET, COMMAND, SELECT, DESELECT, APPLETS, SEED, INTERRUPT, BUDGET, LOAD, START = \
    range(2, 15)
STACK = 15
NOT_INSTALLED, INSTALLED, OTHER_DATA, NOT_LOADED = range(4)          # an applet's state in the list
ALREADY_EXISTS = -139                    # PSA_ERROR_ALREADY_EXISTS
LOAD_CHUNK = 1024
LOAD_STATUS = ["OK", "FORMAT", "PROFILE", "LAYOUT", "AREAS", "STORAGE", "ATOMIC", "NATIVE"]
RESULT_OK, RESULT_ERR, RESULT_TRAP, RESULT_NONE, RESULT_MISUSE = range(5)
TRAPS = {1: "OVERFLOW", 2: "UNDERFLOW", 3: "DIV-ZERO", 4: "NEGATION", 5: "SHIFT", 6: "BOUNDS", 7: "RESPONSE-COUNT",
         8: "TXN-CAPACITY", 9: "COMMIT", 10: "NESTED-TXN", 11: "EXHAUSTED", 12: "VM"}
RAW = 2


def applets(bridge):
    """The applets built into the firmware: a list of (name, binding, SHA-256 of the image, state)."""
    status, out = bridge.call(APPLETS)
    if status != 0:
        raise BridgeError(f"the applet list: status {status}")
    found, i = [], 0
    while i < len(out):
        binding, state, sha, n = out[i], out[i + 1], out[i + 2:i + 34], out[i + 34]
        found.append((out[i + 35:i + 35 + n].decode(), binding, sha, state))
        i += 35 + n
    return found


def load(bridge, image, keep=False):
    """Load an image into the partition's RAM and start it as its only applet (a test build), on new storage, or on
    the storage as it is with keep=True."""
    for off in range(0, len(image), LOAD_CHUNK):
        status, _ = bridge.call(LOAD, struct.pack("<I", off) + image[off:off + LOAD_CHUNK])
        if status != 0:
            raise BridgeError(f"loading the image: status {status}")
    status, out = bridge.call(START, struct.pack("<I", len(image)) + (b"\x01" if keep else b""))
    if status != 0:
        raise BridgeError(f"starting the image: status {status}")
    if out[0] != 0:
        raise BridgeError("cl_vm_load failed: " + (LOAD_STATUS[out[0]] if out[0] < len(LOAD_STATUS) else "no room"))


class TfmCard:
    """An applet in the CARDLANG partition, with the card interface of src/cardlang/harness/README.md. With
    loaded=True, the image is loaded into the partition's RAM. Otherwise the applet is the one built from exactly this
    image: the firmware must hold it (ports/tfm/upstream/build.sh, CARDLANG_TFM_IMAGES)."""

    def __init__(self, bridge, image, loaded=False):
        import hashlib
        self.bridge, self.image, self.loaded, self.restarts = bridge, image, loaded, 0
        if loaded:
            load(bridge, image)
            self.index, self.binding = 0, image[7]
            return
        sha = hashlib.sha256(image).digest()
        table = applets(bridge)
        match = [i for i, (_, _, s, _) in enumerate(table) if s == sha]
        if not match:
            raise BridgeError("the firmware doesn't hold this image; it holds " + ", ".join(t[0] for t in table))
        self.index, self.binding = match[0], table[match[0]][1]

    def _call(self, op, payload=b""):
        status, response, result = self.bridge.call_full(op, bytes([self.index]) + bytes(payload))
        if status != 0:
            raise BridgeError(f"call {op}: status {status}")
        return response, result

    def _entry(self, op, payload=b""):
        """A call that runs the applet: its outcome, which is none if the device restarted."""
        try:
            return self._outcome(*self._call(op, payload))
        except Restarted:
            self._started()
            return ("none",)

    def _started(self):
        """The device has started again. A loaded image was in RAM, so it's loaded again, onto the storage as it is. So
        was the test generator's state: a new seed keeps it from giving the same bytes and keys again."""
        if self.loaded:
            load(self.bridge, self.image, keep=True)
            self.restarts += 1
            self.seed(b"after restart %d" % self.restarts)

    def restart(self):
        self.bridge.restart()
        self._started()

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

    def install(self): return self._entry(INSTALL)
    def session_start(self): return self._entry(SESSION_START)
    def session_end(self): self._call(SESSION_END)

    def reset(self):
        status, _ = self.bridge.call(RESET)
        if status != 0:
            raise BridgeError(f"call {RESET}: status {status}")

    def deselect(self): self._call(DESELECT)
    def select(self): return self._entry(SELECT)
    def seed(self, data): self._call(SEED, bytes(data))
    def interrupt_next_commit(self, n=1): self._call(INTERRUPT, struct.pack("<I", n))
    def budget_used(self): return struct.unpack("<I", self._call(BUDGET)[0])[0]

    def command(self, request, capacity):
        return self._entry(COMMAND, struct.pack("<H", capacity) + bytes(request))


# ------------------------------------------------------------------ the harness backend `tfm`
def build_tree():
    """The build folder of ports/tfm/upstream/build.sh: CARDLANG_TFM_BUILD, or ports/tfm/upstream/build."""
    import pathlib
    from cardlang import layout
    L = layout.at(); named = os.environ.get("CARDLANG_TFM_BUILD")
    return L.root / pathlib.Path(named).expanduser() if named else L.tfm / "upstream" / "build"


_board_card = None                       # the finaliser of the card a board is, while there is one


def build(files, binding):
    """A card for a program: its image loaded into a newly started QEMU, which stops when the card goes away. A board is
    one card at a time: building another finishes the one before, which can't be used after."""
    global _board_card
    import weakref
    from cardlang.compiler import compiler
    image = compiler.compile_image(files, binding, debug=False)
    tree = build_tree()
    bl2, firmware = tree / "spe" / "bin" / "bl2.axf", tree / "ns" / "bin" / "tfm_s_ns_signed.bin"
    if not os.environ.get("CARDLANG_TFM_PORT") and not (bl2.exists() and firmware.exists()):
        raise SystemExit(f"TF-M with the CARDLANG partition is not built in {tree}: see ports/tfm/README.md")
    if os.environ.get("CARDLANG_TFM_PORT") and _board_card is not None:
        _board_card()                        # it holds the board's port
    bridge = Bridge(bl2, firmware, qemu=os.environ.get("CARDLANG_QEMU", "qemu-system-arm"))
    try:
        card = TfmCard(bridge, image, loaded=True)
    except BaseException:
        bridge.close()
        raise
    finish = weakref.finalize(card, _finish, bridge, os.environ.get("CARDLANG_TFM_STACK_LOG"))
    if os.environ.get("CARDLANG_TFM_PORT"):
        _board_card = finish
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
