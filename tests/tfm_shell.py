"""Types the commands of the shell on the device vault (ports/tfm/shell/) and checks the answers, on QEMU or on a board.

    uv run python -I tests/tfm_shell.py <build folder of ports/tfm/shell/build.sh> [--without-demo] [--fuzz <calls>]

It plays a reader who tries everything, each part on a new device:
- **the commands:** provisioning, the lock, signatures, sealing, counters, PCRs, the backend, and each attack, which must
  be refused. A read of secure memory must restart the device, and leave the vault as it was. Signatures and the
  certificate request are verified with `cryptography`. The commands that the shell prints for OpenSSL run as they are,
  where there are a POSIX shell and OpenSSL;
- **the journal:** a power cut in each kind of change must leave the old state. On QEMU, what `journal` shows is also
  compared with the flash itself, as tests/journal_reader.py reads it;
- **malformed calls,** with --fuzz, on a build with CONFIG_CARDLANG_SHELL_FUZZ: none may restart the device.

--without-demo is for a build with CARDLANG_TFM_DEMO=OFF, which must refuse the two calls behind the `journal` commands.

On QEMU the parts run side by side. On a board they run one after the other, with the variables that
src/cardlang/harness/tfm_bridge.py describes: CARDLANG_TFM_PORT, CARDLANG_TFM_RESET and CARDLANG_TFM_NEW_DEVICE. Each
part then **erases the board.**

Not a row of run_checks: it runs in the TF-M workflow, on Linux.
"""
import argparse
import base64
import json
import os
import re
import shlex
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from cryptography import x509
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

sys.path.insert(0, str(Path(__file__).resolve().parent))
from journal_reader import Region                         # noqa: E402

PROMPT = "vault:~$ "
STARTED = "The Tab key lists the commands"      # the last line that the shell prints when the device starts
FLASH_ADDR, FLASH_SIZE = 0x0030B000, 32 * 4096   # the journal's region on AN521, at its normal-world address
ATTEST_LABEL = b"CardLang device-vault attest v1"
TERMINAL_CODES = re.compile(r"\x1b(\[[0-9;?]*[A-Za-z]|[78])")
POLL = 0.02
FUZZ_STEP = 500                                  # malformed calls in one command
MAX_RESTARTS = 12                                # restarts within which the journal makes a checkpoint


class ShellError(Exception):
    pass


class Device:
    """A new device with the shell on it, and what it has printed."""

    def __init__(self, build, qemu):
        self.output = bytearray()
        self.process = self.port = self.control = None
        self.closing = False
        try:
            if os.environ.get("CARDLANG_TFM_PORT"):
                self._start_board(build)
            else:
                self._start_qemu(build, qemu)
            self.wait(STARTED, 0, 30)
            self.wait(PROMPT, self.text().index(STARTED))
        except BaseException:
            self.close()
            raise

    def _start_qemu(self, build, qemu):
        with socket.create_server(("127.0.0.1", 0)) as server:
            self.process = subprocess.Popen(
                [qemu, "-M", "mps2-an521", "-display", "none", "-monitor", "none", "-serial", "stdio",
                 "-device", f"loader,file={build / 'zephyr' / 'tfm_merged.hex'}",
                 "-qmp", f"tcp:127.0.0.1:{server.getsockname()[1]}"],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            server.settimeout(30)
            self.control = server.accept()[0].makefile("rw", encoding="utf-8", newline="\n")
        self.control.readline()                  # QEMU's greeting
        self._command("qmp_capabilities")
        self._read_from(lambda: self.process.stdout.read1(4096))

    def _start_board(self, build):
        import serial
        for name in ("CARDLANG_TFM_RESET", "CARDLANG_TFM_NEW_DEVICE"):
            if not os.environ.get(name):
                raise ShellError(f"{name} must name a command (src/cardlang/harness/tfm_bridge.py)")
        subprocess.run([*shlex.split(os.environ["CARDLANG_TFM_NEW_DEVICE"]), str(build)], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        baud = int(os.environ.get("CARDLANG_TFM_BAUD") or 115200)
        self.port = serial.Serial(os.environ["CARDLANG_TFM_PORT"], baud, timeout=0.05)
        self._read_from(lambda: self.port.read(self.port.in_waiting or 1) or None)
        subprocess.run(shlex.split(os.environ["CARDLANG_TFM_RESET"]), check=True, stdout=subprocess.DEVNULL)

    def _read_from(self, read):
        """Collects the output in a thread. read() gives bytes, None for none yet, or b"" at the end."""
        def pump():
            while not self.closing:
                piece = read()
                if piece == b"":
                    return
                self.output += piece or b""
        self.reader = threading.Thread(target=pump, daemon=True)
        self.reader.start()

    def _command(self, name, **arguments):
        """One command of QEMU's own protocol (QMP). Events that come before its answer are skipped."""
        self.control.write(json.dumps({"execute": name, "arguments": arguments}) + "\n")
        self.control.flush()
        while True:
            answer = json.loads(self.control.readline())
            if "error" in answer:
                raise ShellError(f"QEMU refused {name}: {answer['error']}")
            if "return" in answer:
                return

    def text(self, start=0):
        """The output from a place on, as a terminal without colours would show it."""
        return TERMINAL_CODES.sub("", self.output[start:].decode(errors="replace")).replace("\r", "")

    def wait(self, wanted, start, seconds=20):
        """The output from a place on, once it has the wanted text."""
        deadline = time.monotonic() + seconds
        while wanted not in (text := self.text(start)):
            if time.monotonic() > deadline:
                raise ShellError(f"no {wanted!r} within {seconds} s, only:\n{text[-1500:]}")
            time.sleep(POLL)
        return text

    def type(self, line):
        """Sends a line whole, since a board's USB bridge can lose characters sent one by one. The result is the place
        in the output where its answer will start."""
        start = len(self.output)
        data = line.encode() + b"\r"
        if self.port is not None:
            self.port.write(data)
        else:
            self.process.stdin.write(data)
            self.process.stdin.flush()
        return start

    def run(self, line, seconds=20):
        """The answer to a command, without the command and the next prompt."""
        text = self.wait("\n" + PROMPT, self.type(line), seconds)
        return text.split("\n", 1)[1].rsplit(PROMPT, 1)[0].rstrip()

    def ask(self, line, question, answer):
        """A command that asks a question before it does something."""
        start = self.type(line)
        self.wait(question, start)
        self.type(answer)
        return self.wait("\n" + PROMPT, start)

    def run_until_restart(self, line, start=None):
        """A command that must end in a restart of the device."""
        place = self.type(line)
        text = self.wait(STARTED, place if start is None else start)
        self.wait(PROMPT, place + len(self.output[place:].split(STARTED.encode())[0]))
        return text

    def flash(self, overwrite):
        """The journal, read from QEMU's flash. A board has no way to give it."""
        with tempfile.TemporaryDirectory() as folder:
            dump = Path(folder) / "flash"
            self._command("pmemsave", val=FLASH_ADDR, size=FLASH_SIZE, filename=str(dump))
            return Region(dump.read_bytes(), unit=16 if overwrite else 8, overwrite=overwrite)

    def close(self):
        self.closing = True
        if self.process is not None:
            self.process.kill()
            self.process.wait()
        if self.port is not None:
            self.reader.join(1)                  # closing a port while it reads crashes pyserial on Windows
            self.port.close()
        if self.control is not None:
            self.control.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


class Checks:
    """The results of one part. Parts print side by side, so each line names its own."""
    lock = threading.Lock()

    def __init__(self, part):
        self.part, self.count, self.failures = part, 0, 0

    def __call__(self, name, ok, detail=""):
        self.count += 1
        self.failures += not ok
        with self.lock:
            print(f"[ok    ] {self.part}: {name}" if ok else f"[FAILED] {self.part}: {name}:\n{detail}", flush=True)

    def answer(self, device, line, *wanted, **options):
        """Runs a command, and checks that each pattern is in its answer."""
        answer = device.run(line, **options)
        missing = [w for w in wanted if not re.search(w, answer, re.MULTILINE)]
        self(line if len(line) < 70 else line[:67] + "...", not missing, f"no {missing} in:\n{answer}")
        return answer


# ------------------------------------------------------------------ the commands
def pem_in(answer):
    found = re.search(r"-----BEGIN .*?-----END [A-Z ]+-----", answer, re.DOTALL)
    if not found:
        raise ShellError("no PEM in:\n" + answer)
    return found[0] + "\n"


def run_printed_commands(answer, key):
    """Runs the commands for a PC that an answer has, with the device's key in key.pem. The result is what OpenSSL says and
    the message file, or None where they can't run."""
    if os.name != "posix" or not shutil.which("openssl"):
        return None
    commands = [line for line in answer.split("\n") if re.match(r"(printf|echo|openssl) ", line)]
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / "key.pem").write_text(key)
        if "BEGIN CERTIFICATE REQUEST" in answer:
            (Path(folder) / "csr.pem").write_text(pem_in(answer))
        done = subprocess.run(["sh", "-c", "\n".join(commands)], cwd=folder, capture_output=True, text=True)
        message = Path(folder) / "message"
        return done.stdout + done.stderr, message.read_bytes() if message.exists() else None


def check_signature(checks, answer, key, message):
    signature = re.search(r"^signature  (\S+)$", answer, re.MULTILINE)
    try:
        serialization.load_pem_public_key(key.encode()).verify(base64.b64decode(signature[1]), message,
                                                               ec.ECDSA(hashes.SHA256()))
        checks("  its signature is the device's", True)
    except (InvalidSignature, TypeError, ValueError) as e:
        checks("  its signature is the device's", False, f"{e!r} for {message!r} in:\n{answer}")
    printed = run_printed_commands(answer, key)
    if printed is not None:
        checks("  OpenSSL accepts it, with the printed commands", "Verified OK" in printed[0] and printed[1] == message,
               f"{printed}\n{answer}")


def check_request(checks, answer, key):
    request = x509.load_pem_x509_csr(pem_in(answer).encode())
    public = request.public_key().public_bytes(serialization.Encoding.PEM,
                                               serialization.PublicFormat.SubjectPublicKeyInfo).decode()
    checks("  its signature, name and key are right", request.is_signature_valid and public == key and
           request.subject.rfc4514_string() == "CN=sensor-17", answer)
    printed = run_printed_commands(answer, key)
    if printed is not None:
        checks("  OpenSSL accepts it, with the printed command", re.search(r"verif\w+ OK", printed[0], re.IGNORECASE) and
               "sensor-17" in printed[0], printed)


def lock_vault(device, answer="yes"):
    return device.ask("vault lock", "Type yes to lock the vault: ", answer)


def provision(checks, device):
    """The new vault, up to its lock. The result is the device's public key, in PEM."""
    checks.answer(device, "vault info", r"^phase +provisioning$", r"^signatures +0$")
    checks.answer(device, "vault sign hello", "NotProvisioned", "once it's locked")
    key = pem_in(checks.answer(device, "vault pubkey", "BEGIN PUBLIC KEY"))
    check_request(checks, checks.answer(device, "vault csr sensor-17", "BEGIN CERTIFICATE REQUEST"), key)
    checks("no lock without a backend key", "NoBackendKey" in (text := lock_vault(device)), text)
    checks.answer(device, "vault backend_key", "now has the server's public key")
    checks("no lock without a yes", "isn't locked" in (text := lock_vault(device, "no")), text)
    checks("the lock", "The vault is locked" in (text := lock_vault(device)), text)
    checks.answer(device, "vault csr late", "Locked")
    checks.answer(device, "vault info", r"^phase +locked, in use$")
    return key


def use_vault(checks, device, key):
    """What a locked vault does. The result is a sealed blob in hex."""
    for text in ("hello", "it's 5 o'clock %s $HOME"):
        check_signature(checks, checks.answer(device, f'vault sign "{text}"', "^signature "), key, text.encode())
    for count, nonce in ((3, "0123456789abcdef"), (4, "a nonce with 'quotes' in it")):
        answer = checks.answer(device, f'vault attest "{nonce}"', rf"so far, {count}\.")
        check_signature(checks, answer, key, ATTEST_LABEL + nonce.encode() + count.to_bytes(4, "big"))
    checks.answer(device, "vault attest short", "16 to 64 characters")

    blob = checks.answer(device, 'vault seal wifi "my password"', "^[0-9a-f]{60,}$", "as wifi").split("\n")[0]
    checks.answer(device, "vault unseal wifi", "^my password$")
    checks.answer(device, f"vault unseal {blob}", "^my password$")
    checks.answer(device, "vault unseal nothing", "no blob named nothing")
    checks.answer(device, "vault seal averyveryverylongname text", "1 to 15 characters")
    checks.answer(device, "vault seal long " + "z" * 230, "as long")
    checks.answer(device, "vault unseal long", "^z{230}$")

    checks.answer(device, "vault counter read 0", "is at 0$")
    checks.answer(device, "vault counter inc 1", "is at 1$")
    checks.answer(device, "vault counter raise 1 10", "is at 10$")
    checks.answer(device, "vault counter raise 1 5", "NotHigher")
    checks.answer(device, "vault counter read 9", "BadCounter")

    checks.answer(device, "vault pcr read 0", "^0{64}$")
    checks.answer(device, 'vault pcr extend 0 "app v1"', "^[0-9a-f]{64}$")
    checks.answer(device, "vault pcr read 7", "BadPcr")
    checks.answer(device, "vault seal boot secret 3 0,2", "as boot")
    checks.answer(device, "vault unseal boot", "^secret$")
    checks.answer(device, "vault pcr extend 0 evil", "^[0-9a-f]{64}$")
    checks.answer(device, "vault unseal boot", "PcrMismatch")
    checks.answer(device, "vault seal x y 0 7", "isn't a list of PCRs")
    return blob


def run_counter(checks, device):
    """`vault counter run`, stopped with Enter. The result is where the counter is."""
    start = device.type("vault counter run 2")
    device.wait("counter 2 is at 20\n", start, 60)
    device.type("")
    last = re.findall(r"^counter 2 is at (\d+)$", device.wait("\n" + PROMPT, start), re.MULTILINE)[-1]
    checks.answer(device, "vault counter read 2", f"is at {last}$")
    return last


def attack(checks, device, blob):
    checks.answer(device, "attack replay", "no command to replay")
    checks.answer(device, 'backend send "start the pump"', "command 1", "accepted")
    checks.answer(device, "backend send again", "command 2", "accepted")
    checks.answer(device, "attack replay", "recorded command 2", "The vault refused: Replayed", "already accepted")
    checks.answer(device, "tfm version", r"\d+\.\d+\.\d+")
    checks.answer(device, "tfm random", "^[0-9a-f]{32}$")
    checks.answer(device, "tfm random 99", "1 to 64")
    checks.answer(device, "tfm key", "It signs", "refuses to export it, with status -133")
    checks.answer(device, "attack pointer", r"in the shell's memory: +status 0", r"get a copy of it: +status -\d+",
                  r"overwrite it: +status -\d+", "refused the other two")
    places = range(0, len(blob) // 2, 9)
    refused = [i for i in places if "The vault refused: " in device.run(f"attack flip wifi {i}")]
    checks("attack flip wifi, a byte in 9", refused == list(places), f"only {refused}")
    checks.answer(device, "attack flip wifi 40", "The vault refused: BadBlob")
    checks.answer(device, "attack flip wifi 999", "has bytes 0 to")
    checks.answer(device, "attack export_key", "refused all 32 calls")
    checks.answer(device, "attack session", "the record of the boot stays")
    checks.answer(device, "attack rollback wifi", "sealed when counter 0 was at 0", "raises the counter to 1",
                  "The vault refused: RolledBack")
    checks.answer(device, "vault seal newer text", "has the value of counter 0 in it, which is 1 now")
    checks.answer(device, "attack flip wifi 5", "byte 5 was 00, and is now 01", "The vault refused: BadBlob")
    checks.answer(device, "attack read ordinary", "It has 0x600df00d")


def survive_restarts(checks, device, key, blob, counter):
    """Reads of secure memory, which the hardware blocks, and the vault after the restarts."""
    text = device.run_until_restart("attack read secure")
    checks("attack read secure", re.search("secure ?fault", text, re.IGNORECASE) and "It has" not in text, text)
    checks.answer(device, "vault info", r"^phase +locked, in use$", r"^signatures +4$")
    checks.answer(device, "vault counter read 1", "is at 10$")
    checks.answer(device, "vault counter read 2", f"is at {counter}$")
    checks.answer(device, "vault pcr read 0", "^0{64}$")
    checks.answer(device, "vault pubkey", re.escape(key.strip()))
    check_signature(checks, checks.answer(device, "vault sign after", "^signature "), key, b"after")
    checks.answer(device, f"vault unseal {blob}", "RolledBack")
    checks.answer(device, "backend send later", "command 3", "accepted")
    kept = device.run('vault seal keep "still here"').split("\n")[0]
    image = "0x00000400" if device.port is not None else "0x10080400"
    text = device.run_until_restart(f"attack read {image}")
    checks(f"attack read {image}, in the secure image", "It has" not in text, text)
    checks.answer(device, f"vault unseal {kept}", "^still here$")


def check_commands(checks, device):
    key = provision(checks, device)
    blob = use_vault(checks, device, key)
    counter = run_counter(checks, device)
    attack(checks, device, blob)
    survive_restarts(checks, device, key, blob, counter)


# ------------------------------------------------------------------ the journal
RECORD_LINES = [
    (r"segment of (\d+) +(data|keys), (\d+) bytes? at (\d+)(, commits itself)?$", lambda m: (
        "committed segment" if m[5] else "segment", int(m[1]), 0 if m[2] == "data" else 1, int(m[3]), int(m[4]), 0)),
    (r"COMMIT (\d+) +of (\d+) segment", lambda m: ("commit", int(m[1]), 0, 0, 0, int(m[2]))),
    (r"cancel of (\d+) +update (\d+)", lambda m: ("cancel", int(m[1]), 0, 0, 0, int(m[2]))),
    (r"the next record is a copy of the one at (\d+) in log sector #(\d+)", lambda m: (
        "retry", 0, 0, 0, int(m[1]), int(m[2]))),
    (r"seal: the copy of (\d+)", lambda m: ("seal", int(m[1]), 0, 0, 0, 0)),
    (r"stop: ", lambda m: ("stop", 0, 0, 0, 0, 0)),
    (r"NOT A VALID RECORD", lambda m: ("broken", 0, 0, 0, 0, 0)),
]


def records_shown(text):
    """The records in an answer: their places, and what the shell says of them."""
    found = []
    for line in text.split("\n"):
        if at := re.match(r"  at +(\d+)  (.*)", line):
            known = [(int(at[1]), *make(m)) for pattern, make in RECORD_LINES if (m := re.match(pattern, at[2]))]
            found.append(known[0] if known else line)
    return found


def as_shown(record):
    """A record of the reader's, in the form of records_shown()."""
    number = record.number if record.kind in ("commit", "cancel", "retry") else 0
    return record.position, record.kind, record.tag, record.partition, len(record.data), record.offset, number


class JournalView:
    """What the shell shows of the journal, against the flash. On a board, there is only the shell's word."""

    def __init__(self, checks, device):
        self.checks, self.device = checks, device
        shown = checks.answer(device, "journal show", r"^\d+ sectors of 4096 bytes, in ", "^The log has the changes")
        self.overwrite = "written over in place" in shown
        self.compares = device.port is None
        self.sizes = []
        if self.compares:
            # On a new device, the installation has written each partition whole.
            segments = [s for _, _, group in self.flash().commits() for s in group]
            self.sizes = [max(s.offset + len(s.data) for s in segments if s.partition == p) for p in (0, 1)]

    def flash(self):
        return self.device.flash(self.overwrite)

    def data(self):
        """What the journal holds, or None on a board."""
        return self.flash().partitions(self.sizes) if self.compares else None

    def compare(self, when):
        if not self.compares:
            return
        shown, flash, wrong = self.device.run("journal show"), self.flash(), []
        for i, page in enumerate(flash.base):
            state = f"page {page.page}, version {page.version}, with the commits up to {page.applied}" if page else "spare"
            if f"  sector {i:<2}  {state}" not in shown:
                wrong.append(f"sector {i} isn't shown as: {state}")
        newest = max(sector.number for sector in flash.log)
        for i, sector in enumerate(flash.log, len(flash.base)):
            line = re.search(rf"^  sector {i:<2}  #(\d+), (.*)$", shown, re.MULTILINE)
            if not sector.number:
                wrong += [f"sector {i} has no header, but is shown"] if line else []
                continue
            if not line or int(line[1]) != sector.number or ("being written" in line[2]) != (sector.number == newest):
                wrong.append(f"log sector #{sector.number}: {line and line[0]}")
                continue
            records = records_shown(self.device.run(f"journal show {sector.number}"))
            if records != [as_shown(r) for r in sector.records]:
                wrong.append(f"the records of log sector #{sector.number}: {records}")
        count = sum(len(sector.records) for sector in flash.log)
        self.checks(f"the flash has what is shown, {when}, {count} records", not wrong, "\n".join(wrong) + "\n" + shown)

    def watch(self, line):
        """Runs a command with `journal watch` on: it must show just the records that are new in the flash."""
        before = self.flash() if self.compares else None
        answer = self.device.run(line)
        shown = records_shown(answer)
        if before is not None:
            old = {(sector.number, r.position) for sector in before.log for r in sector.records}
            new = [as_shown(r) for sector in self.flash().in_order() for r in sector.records
                   if (sector.number, r.position) not in old]
            self.checks(f"watching {line}: {len(new)} records", shown == new, f"new: {new}, shown:\n{answer}")
        return answer, shown

    def cut(self, line, commit=1, asks=False, keeps_data=True):
        """Cuts the power at a commit of a command. The old state must be there after the restart."""
        name = f"a cut of {line}"
        before = self.data()
        self.checks.answer(self.device, f"journal cut {commit}", f"^The power will fail at commit {commit} from now")
        if asks:
            start = self.device.type(line)
            self.device.wait("Type yes", start)
            self.device.run_until_restart("yes", start)
        else:
            self.device.run_until_restart(line)
        shown = records_shown(self.device.run("journal show"))
        end = "stop" if self.overwrite else "broken"
        self.checks(f"{name} leaves half a commit", any(r[1] == end for r in shown), shown)
        self.compare(f"after {name}")
        if keeps_data and self.compares:
            self.checks(f"{name} changes nothing", self.data() == before)


def check_checkpoint(checks, device, view):
    """Restarts until the journal makes a checkpoint, which `journal watch` must show as it is in the flash."""
    for i in range(MAX_RESTARTS):
        device.run_until_restart("attack read secure")
        device.run("journal watch on")
        answer = device.run(f"vault counter inc {i % 6 + 2}")
        if "checkpoint: page" in answer:
            page = next((n, p) for n, p in enumerate(view.flash().base) if p)
            line = f"checkpoint: page 0 is now in sector {page[0]}, with the commits up to {page[1].applied}"
            checks("a checkpoint is shown as it is", line in answer, f"no {line!r} in:\n{answer}")
            view.compare("after the checkpoint")
            return
    checks("a checkpoint is shown as it is", False, f"none in {MAX_RESTARTS} restarts")


def check_journal(checks, device):
    view = JournalView(checks, device)
    view.compare("on a new device")

    view.cut("vault backend_key")
    checks.answer(device, "journal show", "is missing, so its 2 segments don't count")
    checks("the vault has no backend key then", "NoBackendKey" in (text := lock_vault(device)), text)
    checks.answer(device, "vault backend_key", "now has the server's public key")
    view.cut("vault lock", asks=True)
    checks.answer(device, "vault info", r"^phase +provisioning$")
    checks("the lock works then", "The vault is locked" in (text := lock_vault(device)), text)

    checks.answer(device, "journal watch on", "new records")
    for line, stores in (("vault counter inc 0", True), ("vault sign text", True), ("backend send hi", True),
                         ("attack replay", False), ("vault info", False)):
        answer, records = view.watch(line)
        checks(f"{line} stores {'something' if stores else 'nothing'}", bool(records) == stores, answer)
    device.run("journal watch off")

    view.cut("vault counter inc 0")
    checks.answer(device, "vault counter read 0", "is at 1$")
    view.cut("vault sign text")
    view.cut("vault counter run 5", commit=5, keeps_data=False)
    checks.answer(device, "vault counter read 5", "is at 4$")

    before = view.data()
    device.run_until_restart("attack read secure")
    checks("a restart changes nothing", view.data() == before)
    if view.compares:
        check_checkpoint(checks, device, view)


def check_no_journal(checks, device):
    """A build without the demo calls: nothing shows the journal or cuts the power."""
    for line in ("journal show", "journal watch on", "journal cut"):
        checks.answer(device, line, "built without CARDLANG_TFM_DEMO")
    checks.answer(device, "vault backend_key", "now has the server's public key")
    checks("the lock", "The vault is locked" in (text := lock_vault(device)), text)


# ------------------------------------------------------------------ malformed calls
def check_malformed_calls(checks, device, calls):
    device.run("vault backend_key")
    lock_vault(device)
    for first in range(0, calls, FUZZ_STEP):
        start = device.type(f"fuzz {first} {min(FUZZ_STEP, calls - first)}")
        text = device.wait("\n" + PROMPT, start, 120)
        if "the partition answers." not in text or STARTED in text:
            checks(f"malformed calls from {first} on", False, f"`fuzz {first} {FUZZ_STEP} v` names the call:\n{text}")
            return
    checks(f"{calls} malformed calls, and no restart", True)
    checks.answer(device, "vault info", r"^phase +locked, in use$")
    device.run("vault seal after text")
    checks.answer(device, "vault unseal after", "^text$")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build", type=Path)
    ap.add_argument("--without-demo", action="store_true", help="the build has CARDLANG_TFM_DEMO=OFF")
    ap.add_argument("--fuzz", type=int, default=0, metavar="CALLS", help="also send this many malformed calls")
    ap.add_argument("--qemu", default="qemu-system-arm")
    args = ap.parse_args()

    parts = {"commands": check_commands, "journal": check_no_journal if args.without_demo else check_journal}
    if args.fuzz:
        parts["fuzz"] = lambda checks, device: check_malformed_calls(checks, device, args.fuzz)

    def run_part(name):
        checks = Checks(name)
        try:
            with Device(args.build, args.qemu) as device:
                parts[name](checks, device)
        except (ShellError, subprocess.CalledProcessError, OSError) as e:
            checks("the part ran to its end", False, e)
        return checks

    start = time.monotonic()
    board = bool(os.environ.get("CARDLANG_TFM_PORT"))
    with ThreadPoolExecutor(1 if board else len(parts)) as pool:
        results = list(pool.map(run_part, parts))
    failures = sum(r.failures for r in results)
    print(f"{sum(r.count for r in results)} checks in {time.monotonic() - start:.0f} s")
    print("ALL PASS" if not failures else f"{failures} FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
