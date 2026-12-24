"""Checks of the virtual card (src/cardlang/card/): APDUs, the ISO 7816 transport, and the example applets behind it.

- APDU parsing and building, for every case, short and extended, and malformed input.
- The transport, on two copies of a small echo applet (tests/testdata/echo/): SELECT with full and partial AIDs,
  chaining, extended length, long responses through 61xx and GET RESPONSE, session events, and refusals.
- State files: the echo applet's persistent counter and key, and a FIDO2 credential, survive a restart of the card;
  a changed program or another set of applets refuses the old state; a backend that can't save its state says so.
- The link to the virtual reader (vpcd), against a stand-in for vpcd: the protocol, reconnecting, waiting while
  vpcd is away, and `clc card` as a process of its own, serving the security key.
- The FIDO2 and PIV example checks (examples/*/check.py), replayed through the transport: every request they make
  goes to the security key (examples/security-key.json) as APDUs, once in short APDUs with chaining and GET RESPONSE,
  and once in extended APDUs.

Usage: uv run python -I tests/card_check.py . [--backend NAME]      (default: pyvm)
"""
import sys, os, json, shutil, socket, subprocess, threading, time, tempfile, hashlib, pathlib, importlib.util, io, contextlib, types
from cardlang import layout
from cardlang.harness import scenario
from cardlang.platform import testcrypto
from cardlang.card import apdu, card, iso7816, state, vpcd
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))   # python -I leaves the tests' folder out
from standin_vpcd import StandInVpcd

BACKEND, ARGS = scenario.take_backend(sys.argv[1:], default="pyvm")
ROOT = pathlib.Path(ARGS[0]).resolve() if ARGS else layout.at().root
L = layout.at(ROOT)

results = []
def check(name, cond, detail=""):
    results.append(bool(cond)); print(("PASS " if cond else "FAIL ") + name + ("" if cond else " | " + str(detail)))

def sw(r): return apdu.split(r)[1]
def data(r): return apdu.split(r)[0]

# ------------------------------------------------------------------ APDUs
def apdu_checks():
    cases = [
        (apdu.Command(0x00, 0xA4, 0x04, 0x00), "00A40400"),
        (apdu.Command(0x00, 0xB0, 0, 0, ne=256), "00B0000000"),
        (apdu.Command(0x00, 0xB0, 0, 0, ne=16), "00B0000010"),
        (apdu.Command(0x00, 0xD6, 0, 0, b"\x01\x02"), "00D60000020102"),
        (apdu.Command(0x00, 0xA4, 4, 0, b"\xA0\x00", ne=256), "00A4040002A00000"),
        (apdu.Command(0x00, 0xB0, 0, 0, ne=65536, extended=True), "00B0000000" + "0000"),
        (apdu.Command(0x00, 0xB0, 0, 0, ne=300, extended=True), "00B00000" + "00012C"),
        (apdu.Command(0x00, 0xD6, 0, 0, b"\x07" * 300, extended=True), "00D60000" + "00012C" + "07" * 300),
        (apdu.Command(0x00, 0xD6, 0, 0, b"\x07" * 300, ne=65536, extended=True), "00D60000" + "00012C" + "07" * 300 + "0000"),
    ]
    for want, text in cases:
        raw = bytes.fromhex(text)
        got = apdu.parse(raw)
        built = apdu.build(want.cla, want.ins, want.p1, want.p2, want.data, want.ne, want.extended)
        check(f"APDU {text[:24]}{'...' if len(text) > 24 else ''} parses and builds", got == want and built == raw, f"{got} / {built.hex()}")
    for bad in ("00A404", "00A4040005A000", "00A40400000002A0", "00D600000000", "00D60000000003010203FF"):
        try: apdu.parse(bytes.fromhex(bad)); ok = False
        except apdu.ApduError: ok = True
        check(f"malformed APDU {bad} is refused", ok)

# ------------------------------------------------------------------ the transport, on the echo applet
ECHO1, ECHO2 = bytes.fromhex("F0434C0101"), bytes.fromhex("F0434C020100")

def select(c, aid, ne=256, p2=0x00):
    return c.transmit(apdu.build(0x00, 0xA4, 0x04, p2, aid, ne))

def fetch(c, r):
    """The whole response data: follow 61xx with GET RESPONSE."""
    out = data(r)
    while sw(r) >> 8 == 0x61:
        r = c.transmit(apdu.build(0x00, 0xC0, 0, 0, ne=(sw(r) & 0xFF) or 256))
        out += data(r)
    return out, sw(r)

def transport_checks():
    c = card.load(L.tests / "testdata" / "echo-card.json", BACKEND)
    check("both echo applets install", all(o == ("ok", []) for _, o in c.install()), c.install())
    check("power on returns the ATR", c.power_on() == iso7816.DEFAULT_ATR)
    check("a command with no applet selected: 6985", sw(c.transmit(bytes.fromhex("0001000000"))) == 0x6985)

    r = select(c, ECHO1)
    check("SELECT by full AID runs on_select", (data(r), sw(r)) == (b"\xE0", 0x9000), r.hex())
    r = select(c, bytes.fromhex("F0434C02"))
    check("SELECT by partial AID picks the applet it starts", (data(r), sw(r)) == (b"\xE0", 0x9000) and c.selected.aid == ECHO2, r.hex())
    check("SELECT with P2 0C returns no data", select(c, ECHO1, p2=0x0C) == b"\x90\x00")
    r = select(c, bytes.fromhex("F0434C03"))
    check("SELECT of an unknown AID: 6A82, the selection stays", sw(r) == 0x6A82 and c.selected.aid == ECHO1, r.hex())

    r = c.transmit(apdu.build(0x00, 0x01, 0, 0, b"hello", 256))
    check("a short command and response", (data(r), sw(r)) == (b"hello", 0x9000), r.hex())
    big = bytes(range(256)) * 5                                     # 1280 bytes, the profile's minimum (BP-48)
    parts = [big[i:i + 255] for i in range(0, len(big), 255)]
    for p in parts[:-1]:
        r = c.transmit(apdu.build(0x10, 0x01, 0, 0, p))
        if sw(r) != 0x9000: break
    check("every part of a chain but the last: 9000", sw(r) == 0x9000, r.hex())
    got, last = fetch(c, c.transmit(apdu.build(0x00, 0x01, 0, 0, parts[-1], 256)))
    check("a 1280-byte request in a chain, and its 1280-byte response through 61xx and GET RESPONSE", (got, last) == (big, 0x9000), f"{len(got)} {last:04X}")
    r = c.transmit(apdu.build(0x00, 0x01, 0, 0, big, 65536))
    check("the same request in one extended APDU, answered at once", (data(r), sw(r)) == (big, 0x9000), f"{len(data(r))} {sw(r):04X}")
    r = c.transmit(apdu.build(0x00, 0x03, 0x01, 0x2C, ne=256))
    check("a response longer than Le: the first Le bytes, then 61 2C", len(data(r)) == 256 and sw(r) == 0x612C, f"{len(data(r))} {sw(r):04X}")
    got, last = fetch(c, r)
    check("GET RESPONSE returns the rest", got == bytes(i % 256 for i in range(300)) and last == 0x9000, f"{len(got)}")
    check("GET RESPONSE with nothing left: 6985", sw(c.transmit(bytes.fromhex("00C0000000"))) == 0x6985)
    r = c.transmit(apdu.build(0x00, 0x03, 0x01, 0x2C, ne=256))
    rest = c.transmit(apdu.build(0x80, 0xC0, 0, 0, ne=0x2C))
    ok = sw(r) == 0x612C and (data(rest), sw(rest)) == (bytes(i % 256 for i in range(256, 300)), 0x9000)
    check("GET RESPONSE with CTAP's class 80, as FIDO readers send it, returns the rest", ok, rest.hex())
    check("80 C0 with nothing waiting goes to the applet: its 6D00", sw(c.transmit(bytes.fromhex("80C0000000"))) == 0x6D00)
    r = c.transmit(apdu.build(0x00, 0x03, 0x00, 0x10))
    check("response data without Le: 61 10, then GET RESPONSE", sw(r) == 0x6110 and fetch(c, r)[0] == bytes(range(16)), r.hex())
    c.transmit(apdu.build(0x10, 0x01, 0, 0, b"part"))
    r = c.transmit(apdu.build(0x00, 0x02, 0, 0, ne=256))
    check("a chain broken off by another command: 6883", sw(r) == 0x6883, r.hex())
    over = c.transmit(apdu.build(0x00, 0x01, 0, 0, b"\x00" * (c.max_request + 1), 256))
    check("a request over the card's limit: 6700", sw(over) == 0x6700, over.hex())
    check("a command on logical channel 1: 6881", sw(c.transmit(bytes.fromhex("0101000000"))) == 0x6881)
    check("MANAGE CHANNEL: 6881", sw(c.transmit(bytes.fromhex("0070000001"))) == 0x6881)
    check("a malformed APDU: 6700", sw(c.transmit(bytes.fromhex("0001000005AA"))) == 0x6700)
    check("an application error reaches the host as its status word", sw(c.transmit(bytes.fromhex("0009000000"))) == 0x6D00)

    count = lambda: int.from_bytes(data(c.transmit(apdu.build(0x00, 0x02, 0, 0, ne=256))), "big")
    first = [count(), count()]
    select(c, ECHO2); select(c, ECHO1)
    check("deselection ends the session: the count starts over", first == [1, 2] and count() == 1, first)
    select(c, ECHO1)
    check("a SELECT of the selected applet keeps its session", count() == 2)
    c.power_on(); select(c, ECHO1)
    check("a reset starts a new session", count() == 1)
    c.power_off()
    r = c.transmit(apdu.build(0x00, 0xA4, 0x04, 0x00, ECHO1, 256))
    check("a command after power off powers the card on first", sw(r) == 0x9000 and count() == 1)

# ------------------------------------------------------------------ state files
def restart(card_file, path, seed):
    """A fresh card from the card file, as after a restart of the bridge, with its state restored from path."""
    c = card.load(card_file, BACKEND); c.seed(seed); c.open(path); c.power_on()
    return c

def cmd(c, ins, ne=256):
    r = c.transmit(apdu.build(0x00, ins, 0, 0, ne=ne)); return data(r), sw(r)

def state_checks(tmp):
    echo_card = L.tests / "testdata" / "echo-card.json"
    path = tmp / "echo.state"
    if BACKEND != "pyvm":
        try: card.load(echo_card, BACKEND).open(path); refused = False
        except state.StateError as e: refused = "use pyvm" in str(e)
        check(f"a state file on {BACKEND} is refused, with a hint", refused)
        return
    c = restart(echo_card, path, b"first run")
    check("open() installs the applets and writes the state file", path.exists() and all(a.installed for a in c.applets))
    select(c, ECHO1)
    counts = [cmd(c, 0x04)[0], cmd(c, 0x04)[0]]
    generated = cmd(c, 0x05)[1]
    public, pub_sw = cmd(c, 0x06)
    check("the echo applet counts, and makes a persistent key", counts == [b"\x00\x00\x00\x01", b"\x00\x00\x00\x02"] and generated == 0x9000
          and pub_sw == 0x9000 and len(public) == 65, f"{counts} {generated:04X} {pub_sw:04X}")
    before = os.stat(path).st_mtime_ns, path.read_bytes()
    cmd(c, 0x02); select(c, ECHO1)
    check("a command that commits nothing leaves the file alone", (os.stat(path).st_mtime_ns, path.read_bytes()) == before)
    doc = json.loads(path.read_text(encoding="utf-8"))
    check("the file says what it is, and that it holds private keys in the clear",
          doc["format"] == state.FORMAT and "private keys" in doc["warning"] and not list(tmp.glob("*.tmp")), str(doc)[:80])

    c = restart(echo_card, path, b"second run")
    select(c, ECHO1)
    check("after a restart the persistent counter goes on", cmd(c, 0x04)[0] == b"\x00\x00\x00\x03")
    check("after a restart the persistent key is the same", cmd(c, 0x06)[0] == public)
    check("after a restart the key can't be made again: it exists", cmd(c, 0x05)[1] >> 8 == 0x6F)
    select(c, ECHO2)
    check("the other applet's state is its own", cmd(c, 0x04)[0] == b"\x00\x00\x00\x01")

    changed = tmp / "changed"; shutil.copytree(L.tests / "testdata" / "echo", changed / "echo")
    source = changed / "echo" / "echo.card"
    source.write_text(source.read_text(encoding="utf-8").replace("persistent stored: u32;", "persistent stored: u32;\npersistent extra: u32;"), encoding="utf-8")
    shutil.copy(echo_card, changed / "echo-card.json")
    try: restart(changed / "echo-card.json", path, b"x"); refused = None
    except state.StateError as e: refused = str(e)
    check("a changed program refuses the old state", refused and "has changed" in refused, refused)
    (tmp / "one.json").write_text(json.dumps({"applets": [{"program": str(L.tests / "testdata" / "echo"), "aid": "F0434C0101"}]}), encoding="utf-8")
    try: restart(tmp / "one.json", path, b"x"); refused = None
    except state.StateError as e: refused = str(e)
    check("another set of applets refuses the old state", refused and "the card has" in refused, refused)

    # A FIDO2 credential, registered, then used after a restart.
    fido = load_check(L.examples / "fido2" / "check.py")
    key_card, key_path = L.examples / "security-key.json", tmp / "security-key.state"
    def ctap(c, code, params):
        r = c.transmit(apdu.build(0x80, 0x10, 0x00, 0x00, bytes([code]) + fido.enc(params), 256))
        body, last = fetch(c, r)
        return (body[0], fido.dec(body, 1)[0] if len(body) > 1 else None) if last == 0x9000 else (None, None)
    rp, cdh = "example.com", hashlib.sha256(b"register").digest()
    c = restart(key_card, key_path, b"first run")
    select(c, FIDO)
    st, att = ctap(c, 0x01, {1: cdh, 2: {"id": rp}, 3: {"id": b"\x07", "name": "bob"}, 4: [{"alg": -7, "type": "public-key"}]})
    ad = att[2] if st == 0 else b""
    n = int.from_bytes(ad[53:55], "big") if ad else 0
    cred, cose = ad[55:55 + n], (fido.dec(ad, 55 + n)[0] if ad else {})
    check("FIDO2: a credential is registered", st == 0 and n > 0 and -2 in cose, st)
    c = restart(key_card, key_path, b"second run")
    select(c, FIDO)
    cdh2 = hashlib.sha256(b"sign in").digest()
    st, ga = ctap(c, 0x02, {1: rp, 2: cdh2, 3: [{"id": cred, "type": "public-key"}]})
    q = (int.from_bytes(cose[-2], "big"), int.from_bytes(cose[-3], "big")) if -2 in cose else None
    valid = st == 0 and q and testcrypto.ecdsa_verify(q, ga[2] + cdh2, fido.der_to_raw(ga[3]))
    check("FIDO2: after a restart, the credential signs in, with a valid signature", valid, st)

# ------------------------------------------------------------------ the link to vpcd
def vpcd_checks(tmp):
    events = []
    reader = StandInVpcd()
    link = vpcd.Link(card.load(L.tests / "testdata" / "echo-card.json", BACKEND), "127.0.0.1", reader.port, log=events.append)
    link.card.open()
    thread = threading.Thread(target=link.serve, daemon=True); thread.start()
    try:
        reader.accept()
        reader.control(vpcd.POWER_ON)
        check("vpcd: the ATR, on request", reader.atr() == iso7816.DEFAULT_ATR)
        r = reader.apdu(apdu.build(0x00, 0xA4, 0x04, 0x00, ECHO1, 256))
        check("vpcd: an APDU and its response", (data(r), sw(r)) == (b"\xE0", 0x9000), r.hex())
        r = reader.apdu(apdu.build(0x00, 0x01, 0, 0, b"x" * 600, 65536))
        check("vpcd: a 600-byte extended APDU and response", (data(r), sw(r)) == (b"x" * 600, 0x9000), f"{len(r)}")
        reader.control(vpcd.POWER_OFF); reader.control(vpcd.POWER_ON)
        r = reader.apdu(apdu.build(0x00, 0x02, 0, 0, ne=256))
        check("vpcd: power off and on end the selection", sw(r) == 0x6985, r.hex())
        reader.drop()
        reader.accept()
        check("vpcd: after the connection drops, the card connects again", reader.atr() == iso7816.DEFAULT_ATR)

        link.remove()
        out = reader.closed(); reader.drop()
        reader.server.settimeout(1.5)
        try: reader.server.accept(); back = True
        except (socket.timeout, TimeoutError): back = False
        check("vpcd: remove() takes the card out: the connection closes, and stays closed", out and not back)
        link.insert()
        reader.accept()
        check("vpcd: insert() puts it back: the card connects again", reader.atr() == iso7816.DEFAULT_ATR)
        tapping = threading.Thread(target=link.tap, kwargs={"seconds": 0.3}); tapping.start()
        out = reader.closed(); reader.drop(); reader.accept(); tapping.join(5)
        check("vpcd: tap() takes the card out and puts it back", out and reader.atr() == iso7816.DEFAULT_ATR)

        busy, go, transmit = threading.Event(), threading.Event(), link.card.transmit
        def slow(raw): busy.set(); go.wait(30); return transmit(raw)
        link.card.transmit = slow
        reader.send(apdu.build(0x00, 0xA4, 0x04, 0x00, ECHO1, 256)); busy.wait(30)
        tapping = threading.Thread(target=link.tap, kwargs={"seconds": 0.1}); tapping.start()
        time.sleep(0.3); go.set()                       # the command takes longer than the tap
        answered = sw(reader.receive()) == 0x9000
        out = reader.closed(); reader.drop(); reader.accept(); tapping.join(5)
        link.card.transmit = transmit
        check("vpcd: a tap during a command takes the card out once it has answered",
              answered and out and reader.atr() == iso7816.DEFAULT_ATR, (answered, out))
    except OSError as e:
        check("vpcd: the conversation", False, repr(e))
    finally:
        link.stop(); thread.join(5); reader.close()
    check("vpcd: the link stops when asked", not thread.is_alive())

    events.clear()
    port = StandInVpcd(); free = port.port; port.close()            # a port where nothing listens
    link = vpcd.Link(card.load(L.tests / "testdata" / "echo-card.json", BACKEND), "127.0.0.1", free, log=events.append)
    thread = threading.Thread(target=link.serve, kwargs={"retry": 0.1}, daemon=True); thread.start()
    time.sleep(0.5); link.stop(); thread.join(5)
    check("vpcd: without a reader, the link says it waits, once, and keeps trying",
          not thread.is_alive() and sum("waiting for the virtual reader" in e for e in events) == 1, events)

    events.clear()
    port = StandInVpcd()                                            # a reader that never asks for the card
    link = vpcd.Link(card.load(L.tests / "testdata" / "echo-card.json", BACKEND), "127.0.0.1", port.port,
                     log=events.append, quiet=0.2)
    thread = threading.Thread(target=link.serve, daemon=True); thread.start()
    port.accept(); time.sleep(1.5)
    said = sum("another card seems to be in" in e for e in events)
    port.control(vpcd.POWER_ON); answers = port.atr() == iso7816.DEFAULT_ATR
    link.stop(); thread.join(5); port.close()
    check("vpcd: a reader that asks for nothing holds another card: the link says so, once, and still answers",
          said == 1 and answers and not thread.is_alive(), events)

    # clc card, as a process of its own, serving the security key with a state file.
    reader = StandInVpcd()
    key_state = tmp / "clc-card.state"
    proc = subprocess.Popen([sys.executable, "-I", "-m", "cardlang.cli", "card", str(L.examples / "security-key.json"),
                             "--host", "127.0.0.1", "--port", str(reader.port), "--state", str(key_state),
                             "--backend", BACKEND if BACKEND == "pyvm" else "pyvm", "--trace"],
                            cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8")
    try:
        reader.accept(timeout=120)
        reader.control(vpcd.POWER_ON)
        check("clc card: the ATR", reader.atr() == iso7816.DEFAULT_ATR)
        r = reader.apdu(apdu.build(0x00, 0xA4, 0x04, 0x00, FIDO, 256))
        check("clc card: SELECT of the FIDO2 applet", (data(r), sw(r)) == (b"FIDO_2_0", 0x9000), r.hex())
        r = reader.apdu(apdu.build(0x80, 0x10, 0x00, 0x00, b"\x04", 256))
        check("clc card: CTAP getInfo", sw(r) == 0x9000 and data(r)[:1] == b"\x00" and len(data(r)) > 10, r.hex())
        r = reader.apdu(apdu.build(0x00, 0xA4, 0x04, 0x00, bytes.fromhex("A000000308"), 256))
        check("clc card: SELECT of the PIV applet by its short AID", sw(r) == 0x9000 and data(r)[:1] == b"\x61", r.hex())
        check("clc card: the state file is written", key_state.exists())
        proc.stdin.write("\n"); proc.stdin.flush()                  # Enter: a tap
        tapped = reader.closed(); reader.drop(); reader.accept(timeout=30)
        check("clc card: Enter taps the card: out of the reader, and back", tapped and reader.atr() == iso7816.DEFAULT_ATR)
        proc.stdin.write("quit\n"); proc.stdin.flush()
        try: proc.wait(20); quitted = proc.returncode == 0
        except subprocess.TimeoutExpired: quitted = False
        check("clc card: quit stops it", quitted)
    except OSError as e:
        check("clc card: the conversation", False, repr(e))
    finally:
        if proc.poll() is None: proc.terminate()
        try: out = proc.communicate(timeout=20)[0]
        except subprocess.TimeoutExpired: proc.kill(); out = proc.communicate()[0]
        reader.close()
    check("clc card: it lists the applets and the state, and traces the APDUs",
          "fido2" in out and "A0 00 00 06 47 2F 00 01" in out and "private keys in the clear" in out
          and "> 00 A4 04 00 08 A0 00 00 06 47 2F 00 01" in out, out[-600:])

# ------------------------------------------------------------------ the example checks, replayed as APDUs
FIDO, PIV = bytes.fromhex("A0000006472F0001"), bytes.fromhex("A0000003080000100001 00".replace(" ", ""))

class ApduCard:
    """The backend interface (src/cardlang/harness/README.md) on top of a VirtualCard: every call becomes APDUs.
    An outcome comes back from the status word, as one that encodes to the same status word (all the checks use)."""
    def __init__(self, vc, aid, other, mode):
        self.vc, self.aid, self.other, self.mode = vc, aid, other, mode
        self.apdus = 0
    def _send(self, raw):
        self.apdus += 1
        return self.vc.transmit(raw)
    def _outcome(self, r):
        body = data(r)
        while sw(r) >> 8 == 0x61:
            r = self._send(apdu.build(0x00, 0xC0, 0, 0, ne=(sw(r) & 0xFF) or 256))
            body += data(r)
        return ("ok", list(body)) if sw(r) == 0x9000 else ("err", "app", sw(r))
    def install(self): return ("ok", [])
    def session_start(self):
        # A backend card has one applet, selected for good; over the transport a host selects it again after a reset.
        self.vc.power_on(); self.select(); return ("ok", [])
    def session_end(self): self.vc.power_off()
    def reset(self): self.vc.security_reset()
    def select(self): return self._outcome(self._send(apdu.build(0x00, 0xA4, 0x04, 0x00, self.aid, 256)))
    def deselect(self): self._send(apdu.build(0x00, 0xA4, 0x04, 0x00, self.other, 256))
    def command(self, request, capacity):
        if len(request) < 4: return self._outcome(self._send(bytes(request)))     # not an APDU: the card says 6700
        head, body = bytes(request[:4]), bytes(request[4:])
        if self.mode == "extended":
            return self._outcome(self._send(apdu.build(*head, body, 65536, extended=True)))
        parts = [body[i:i + 255] for i in range(0, len(body), 255)] or [b""]
        for p in parts[:-1]:
            r = self._send(apdu.build(head[0] | 0x10, *head[1:], p))
            if sw(r) != 0x9000: return self._outcome(r)
        return self._outcome(self._send(apdu.build(*head, parts[-1], 256)))

def load_check(path):
    """Import an example's check.py as a module, without running its main()."""
    saved = sys.argv
    sys.argv = [str(path), str(ROOT), "--backend", BACKEND]
    try:
        spec = importlib.util.spec_from_file_location(f"replay_{path.parent.name}", path)
        module = importlib.util.module_from_spec(spec); spec.loader.exec_module(module)
    finally:
        sys.argv = saved
    return module

def replay_checks():
    for name, aid, other in (("fido2", FIDO, PIV), ("piv", PIV, FIDO)):
        for mode in ("short", "extended"):
            cards = []
            def build(backend, files, binding=None, aid=aid, other=other, mode=mode):
                vc = card.load(L.examples / "security-key.json", BACKEND)
                vc.install()
                cards.append(ApduCard(vc, aid, other, mode))
                return cards[-1]
            module = load_check(L.examples / name / "check.py")
            module.backends = types.SimpleNamespace(build=build)        # only the example's own reference
            out = io.StringIO()
            try:
                with contextlib.redirect_stdout(out): module.main()
            except Exception as e:
                print(out.getvalue()); check(f"{name} check through the transport ({mode} APDUs)", False, repr(e)); continue
            lines = out.getvalue().splitlines()
            fails = [l for l in lines if l.startswith("FAIL")]
            check(f"{name} check through the transport ({mode} APDUs): {len(lines) - 1} checks, {sum(c.apdus for c in cards)} APDUs",
                  lines and lines[-1] == "ALL PASS" and not fails, "; ".join(fails[:3]))

def main():
    apdu_checks()
    transport_checks()
    with tempfile.TemporaryDirectory() as tmp:
        state_checks(pathlib.Path(tmp))
        vpcd_checks(pathlib.Path(tmp))
    replay_checks()
    print("ALL PASS" if all(results) else "FAILURES")
    return all(results)

if __name__ == "__main__":
    sys.exit(0 if main() else 1)
