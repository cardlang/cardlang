"""A scripted session with the CardLang debug adapter, run by tests/run_checks.py.

Starts the debug adapter, cardlang.dap.adapter, as VS Code would, and debugs two runtime tests:
- run-012 (the wallet): a breakpoint in `credit` (line 56) is hit on the scenario's credit command (line 11); the
  stack is credit <- process <- the scenario step; `amount` is 1000 and the globals are readable; step over
  reaches line 57 with `updated` in scope; step in reaches the `Ok` arm (line 59); step out returns to `process`;
  with the breakpoint removed, the scenario runs to its end and passes.
- run-001 (integer traps): the overflow stops as an exception on line 15, before the VM cleans up, so `a` is
  still 255; continuing finishes the scenario.
- two applets, in-process, with a driver of the check's own: two copies of the echo applet (tests/testdata/echo/).
  One breakpoint resolves in both; a command to each stops in that applet, with frames named after it; a step stays in
  the applet it started in.
- a card session: the adapter serves tests/testdata/echo-card.json to a stand-in for vpcd (tests/standin_vpcd.py),
  which plays the host. A breakpoint stops the second applet in the middle of the host's command, with the command as
  the bottom frame; after continuing, the host gets its answer. "Each command" stops before the applet runs; a trap
  stops at its line; the tap request takes the card out of the reader and puts it back.
Usage: uv run python -I tests/dap_check.py .
"""
import sys, json, pathlib, subprocess, queue, time, threading
HERE = pathlib.Path(__file__).resolve().parent
from cardlang import jsonrpc
from cardlang import layout

class Client:
    def __init__(self, repo):
        self.p = subprocess.Popen([sys.executable, "-I", "-m", "cardlang.dap.adapter"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=repo)
        self.ch = jsonrpc.Channel(self.p.stdout, self.p.stdin); self.q = jsonrpc.reader_thread(self.ch)
        self.seq = 1; self.events = []; self.output = []
    def _next(self, timeout=60):
        m = self.q.get(timeout=timeout)
        if m and m.get("type") == "event":
            if m["event"] == "output": self.output.append(m["body"]["output"])
            self.events.append(m)
        return m
    def request(self, command, arguments=None):
        seq = self.seq; self.seq += 1
        self.ch.write({"seq": seq, "type": "request", "command": command, "arguments": arguments or {}})
        while True:
            m = self._next()
            if m and m.get("type") == "response" and m["request_seq"] == seq: return m
    def wait(self, name, timeout=60):
        for i, e in enumerate(self.events):
            if e["event"] == name: return self.events.pop(i)
        end = time.time() + timeout
        while time.time() < end:
            m = self._next(max(0.1, end - time.time()))
            if m and m.get("type") == "event" and m["event"] == name: self.events.remove(m); return m
        raise TimeoutError(name)
    def stack(self): return self.request("stackTrace", {"threadId": 1})["body"]["stackFrames"]
    def locals(self, frame=0):
        scopes = self.request("scopes", {"frameId": frame})["body"]["scopes"]
        out = {}
        for s in scopes:
            for v in self.request("variables", {"variablesReference": s["variablesReference"]})["body"]["variables"]:
                out[(s["name"], v["name"])] = v["value"]
        return out
    def close(self):
        self.request("disconnect", {})
        try: self.p.wait(timeout=10)
        except subprocess.TimeoutExpired: self.p.kill()

class Inbox:
    """A channel for an in-process adapter: what it sends goes to a queue."""
    def __init__(self): self.q = queue.Queue()
    def write(self, m): self.q.put(m)

def two_applets(repo, check):
    from cardlang.dap import adapter
    from cardlang.harness import backends
    echo = layout.at(repo).tests / "testdata" / "echo" / "echo.card"
    line = next(n for n, l in enumerate(echo.read_text(encoding="utf-8").splitlines(), 1) if "response[0..n] = request" in l)
    cards = []
    for _ in range(2):
        c = backends.build("pyvm", [echo.resolve()], "iso7816"); c.install(); c.session_start(); c.select(); cards.append(c)

    class Driver:
        """Two applets; run() sends one echo command to each, then a counting command to the first."""
        owns = staticmethod(lambda path: False)
        def __init__(self): self.current = "-"
        def applets(self): return [("first", cards[0]), ("second", cards[1])]
        def run(self):
            for name, card, req in (("first", cards[0], [0, 1, 0, 0, 0xAA]), ("second", cards[1], [0, 1, 0, 0, 0xBB])):
                self.current = name; card.command(req, 256)
            return 0
        def bottom_frame(self): return {"id": 1000, "name": f"command to {self.current}", "line": 0, "column": 1}

    class TwoApplets(adapter.Adapter):
        def make_driver(self, a): return Driver()

    inbox = Inbox(); ad = TwoApplets(inbox); seq = [0]
    def request(command, arguments=None):
        seq[0] += 1; ad.handle({"seq": seq[0], "type": "request", "command": command, "arguments": arguments or {}})
        while True:
            m = inbox.q.get(timeout=30)
            if m.get("type") == "response" and m["request_seq"] == seq[0]: return m
            if m.get("type") == "event": events.append(m)
    events = []
    def wait(name):
        end = time.time() + 30
        while time.time() < end:
            for i, e in enumerate(events):
                if e["event"] == name: return events.pop(i)
            try: events.append(inbox.q.get(timeout=0.2))
            except queue.Empty: pass
        raise TimeoutError(name)
    def top(): return request("stackTrace", {"threadId": 1})["body"]["stackFrames"]

    request("initialize", {"adapterID": "cardlang"})
    check("two applets: launch", request("launch", {})["success"])
    r = request("setBreakpoints", {"source": {"path": str(echo)}, "breakpoints": [{"line": line}]})
    check("two applets: one breakpoint resolves in both", r["body"]["breakpoints"][0]["verified"]
          and all(tg.code_breaks for tg in ad.targets), [len(tg.code_breaks) for tg in ad.targets])
    request("setExceptionBreakpoints", {"filters": []}); request("configurationDone")
    wait("stopped"); st = top()
    check("two applets: the first applet's command stops there, in that applet",
          st[0]["name"] == "first: process" and st[0]["line"] == line and st[-1]["name"] == "command to first",
          [(f["name"], f["line"]) for f in st])
    request("next", {"threadId": 1}); wait("stopped"); st = top()
    check("two applets: a step stays in the applet", st[0]["name"].startswith("first: ") and st[0]["line"] > line,
          [(f["name"], f["line"]) for f in st])
    request("continue", {"threadId": 1}); wait("stopped"); st = top()
    check("two applets: the second applet's command stops at the same line, in the second applet",
          st[0]["name"] == "second: process" and st[0]["line"] == line and st[-1]["name"] == "command to second",
          [(f["name"], f["line"]) for f in st])
    request("continue", {"threadId": 1})
    check("two applets: the session ends", wait("exited")["body"]["exitCode"] == 0)

def card_session(repo, check):
    sys.path.insert(0, str(HERE))                                   # python -I leaves the tests' folder out
    from standin_vpcd import StandInVpcd
    from cardlang.card import apdu, vpcd
    L = layout.at(repo)
    echo = (L.tests / "testdata" / "echo" / "echo.card").resolve()
    lines = echo.read_text(encoding="utf-8").splitlines()
    echo_line = next(n for n, l in enumerate(lines, 1) if "response[0..n] = request" in l)
    trap_line = next(n for n, l in enumerate(lines, 1) if "value += 1;" in l)
    second = bytes.fromhex("F0434C020100")
    reader = StandInVpcd()
    c = Client(repo)
    def host(raw):
        """Send a command from a thread, since the answer waits while the card is stopped."""
        box = {}
        th = threading.Thread(target=lambda: box.update(r=reader.apdu(raw)), daemon=True); th.start()
        return th, box
    try:
        c.request("initialize", {"adapterID": "cardlang"}); c.wait("initialized")
        r = c.request("launch", {"card": str(L.tests / "testdata" / "echo-card.json"), "noState": True,
                                 "host": "127.0.0.1", "port": reader.port})
        check("card: launch", r["success"], r.get("message"))
        r = c.request("setBreakpoints", {"source": {"path": str(echo)}, "breakpoints": [{"line": echo_line}]})
        check("card: the breakpoint is verified", r["body"]["breakpoints"][0]["verified"], r["body"])
        c.request("setExceptionBreakpoints", {"filters": ["traps"]}); c.request("configurationDone")
        reader.accept(); reader.control(vpcd.POWER_ON)
        r = reader.apdu(apdu.build(0x00, 0xA4, 0x04, 0x00, second, 256))
        check("card: the host selects the second applet", r[-2:] == b"\x90\x00", r.hex())

        th, box = host(apdu.build(0x00, 0x01, 0, 0, b"abc", 256))
        e = c.wait("stopped"); st = c.stack(); v = c.locals()
        check("card: the host's command stops at the breakpoint, in the second applet, with the command as the bottom frame",
              e["body"]["reason"] == "breakpoint" and st[0]["name"] == "echo F0434C020100: process" and st[0]["line"] == echo_line
              and st[-1]["name"].startswith("command 00 01 00 00 03 61 62 63"), [(f["name"], f["line"]) for f in st])
        check("card: its locals read", v.get(("Locals", "n")) == "3", v)
        c.request("setBreakpoints", {"source": {"path": str(echo)}, "breakpoints": []})
        c.request("continue", {"threadId": 1}); th.join(30)
        check("card: after continuing, the host gets its answer", box.get("r") == b"abc\x90\x00", box)

        c.request("setExceptionBreakpoints", {"filters": ["traps", "commands"]})
        th, box = host(apdu.build(0x00, 0x02, 0, 0, ne=256))
        e = c.wait("stopped"); st = c.stack()
        check("card: Each command stops before the applet runs", e["body"]["reason"] == "exception"
              and e["body"].get("text") == "command 00 02 00 00" and len(st) == 1, (e["body"], st))
        c.request("setExceptionBreakpoints", {"filters": ["traps"]}); c.request("continue", {"threadId": 1}); th.join(30)
        check("card: and the command then runs", (box.get("r") or b"")[-2:] == b"\x90\x00", box)

        th, box = host(apdu.build(0x00, 0x07, 0xFF, 0, ne=256))
        e = c.wait("stopped"); st = c.stack()
        check("card: a trap stops at its line", e["body"].get("text") == "trap OVERFLOW" and st[0]["line"] == trap_line,
              (e["body"], [(f["name"], f["line"]) for f in st]))
        c.request("continue", {"threadId": 1}); th.join(30)
        check("card: and the host gets the trap's status word", box.get("r") == b"\x6F\x00", box)

        r = c.request("tap", {})
        out = reader.closed(); reader.drop(); reader.accept()
        check("card: the tap request takes the card out of the reader and puts it back",
              r["success"] and out and reader.atr() == bytes.fromhex("3B888001436172644C616E6719"), r)
    except (OSError, TimeoutError, KeyError) as e:
        check("card: the session", False, repr(e))
    finally:
        try: c.close()
        except Exception: c.p.kill()
        reader.close()

def main(repo):
    ok = True
    def check(name, passed, detail=""):
        nonlocal ok
        ok &= bool(passed); print("PASS" if passed else "FAIL", name, "|", str(detail)[:200])
    run = layout.at(repo).runtime / "run-012-wallet-application"; program = run / "program.card"
    c = Client(repo)
    r = c.request("initialize", {"adapterID": "cardlang", "linesStartAt1": True, "columnsStartAt1": True})
    check("initialize", r["success"] and r["body"].get("supportsConfigurationDoneRequest"), r["body"])
    c.wait("initialized")
    r = c.request("launch", {"scenario": str(run / "scenario.txt"), "program": str(run)}); check("launch", r["success"], r.get("message"))
    r = c.request("setBreakpoints", {"source": {"path": str(program)}, "breakpoints": [{"line": 56}]})
    bps = r["body"]["breakpoints"]; check("the breakpoint is verified", bps and bps[0]["verified"] and bps[0]["line"] == 56, bps)
    c.request("setExceptionBreakpoints", {"filters": ["traps", "expect"]})
    c.request("configurationDone")
    e = c.wait("stopped"); check("stopped at the breakpoint", e["body"]["reason"] == "breakpoint", e["body"])
    st = c.stack()
    check("the stack: credit, process, the scenario step",
          [f["name"] for f in st] == ["credit", "process", "scenario step"] and st[0]["line"] == 56 and st[-1]["line"] == 11,
          [(f["name"], f["line"]) for f in st])
    v = c.locals()
    check("parameters and globals", v.get(("Locals", "amount")) == "1000 (0x3e8)" and v.get(("Globals", "balance")) == "0"
          and v.get(("Globals", "authenticated")) == "true" and ("Locals", "updated") not in v, v)
    r = c.request("evaluate", {"expression": "amount", "frameId": 0, "context": "hover"})
    check("hover evaluates a name", r["success"] and r["body"]["result"] == "1000 (0x3e8)", r.get("body"))
    c.request("next", {"threadId": 1}); c.wait("stopped"); st = c.stack(); v = c.locals()
    check("step over: the next statement, with its local", st[0]["line"] == 57 and v.get(("Locals", "updated")) == "0", (st[0]["line"], v))
    c.request("stepIn", {"threadId": 1}); c.wait("stopped"); st = c.stack()
    check("step in: the Ok arm", st[0]["line"] == 59 and st[0]["name"] == "credit", (st[0]["name"], st[0]["line"]))
    c.request("stepOut", {"threadId": 1}); c.wait("stopped"); st = c.stack()
    check("step out: back in process", st[0]["name"] == "process", (st[0]["name"], st[0]["line"]))
    c.request("setBreakpoints", {"source": {"path": str(program)}, "breakpoints": []})
    c.request("continue", {"threadId": 1})
    e = c.wait("exited"); c.wait("terminated")
    check("runs to the end and passes", e["body"]["exitCode"] == 0 and any("passed" in o for o in c.output), c.output[-1:])
    c.close()
    run = layout.at(repo).runtime / "run-001-integer-traps"
    c = Client(repo)
    c.request("initialize", {"adapterID": "cardlang"}); c.wait("initialized")
    r = c.request("setBreakpoints", {"source": {"path": str(run / "program.card")}, "breakpoints": [{"line": 14}]})
    early = r["body"]["breakpoints"][0]
    c.request("launch", {"scenario": str(run / "scenario.txt")})
    e = c.wait("breakpoint")
    check("a breakpoint set before launch is verified after the build", not early["verified"] and e["body"]["breakpoint"]["verified"]
          and e["body"]["breakpoint"]["id"] == early["id"] and e["body"]["breakpoint"]["line"] == 14, (early, e["body"]))
    c.request("setBreakpoints", {"source": {"path": str(run / "program.card")}, "breakpoints": []})
    c.request("setExceptionBreakpoints", {"filters": ["traps"]}); c.request("configurationDone")
    e = c.wait("stopped"); st = c.stack(); v = c.locals()
    check("a trap stops before the cleanup", e["body"]["reason"] == "exception" and e["body"].get("text") == "trap OVERFLOW"
          and st[0]["line"] == 15 and v.get(("Locals", "a")) == "255 (0xff)", (e["body"], st[0]["line"], v.get(("Locals", "a"))))
    c.request("setExceptionBreakpoints", {"filters": []}); c.request("continue", {"threadId": 1})
    e = c.wait("exited"); check("and the scenario still passes", e["body"]["exitCode"] == 0, c.output[-1:])
    c.close()
    app = layout.at(repo).examples / "fido2"
    c = Client(repo)
    c.request("initialize", {"adapterID": "cardlang"}); c.wait("initialized")
    c.request("launch", {"scenario": str(app / "getinfo.scenario")})          # the program: the scenario's project
    lines = (app / "ctap.card").read_text(encoding="utf-8").splitlines()
    first = next(i for i, l in enumerate(lines) if l.startswith("function get_info(")) + 2     # its first statement
    r = c.request("setBreakpoints", {"source": {"path": str(app / "ctap.card")}, "breakpoints": [{"line": first}]})
    c.request("setExceptionBreakpoints", {"filters": []}); c.request("configurationDone")
    e = c.wait("stopped"); st = c.stack()
    check("an applet: a breakpoint in the FIDO2 getInfo handler", r["body"]["breakpoints"][0]["verified"] and st[0]["name"] == "get_info"
          and st[0]["line"] == first and st[-1]["line"] == 6, [(f["name"], f["line"]) for f in st])
    c.request("setBreakpoints", {"source": {"path": str(app / "ctap.card")}, "breakpoints": []}); c.request("continue", {"threadId": 1})
    e = c.wait("exited"); check("and its scenario passes", e["body"]["exitCode"] == 0, c.output[-1:])
    c.close()
    two_applets(repo, check)
    card_session(repo, check)
    print("ALL PASS" if ok else "FAILURES")
    return ok

if __name__ == "__main__":
    sys.exit(0 if main(pathlib.Path(sys.argv[1]).resolve()) else 1)
