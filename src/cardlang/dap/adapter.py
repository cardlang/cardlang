"""The CardLang debug adapter: the Debug Adapter Protocol over standard input and output.

It runs a scenario file (src/cardlang/harness/README.md) against an applet on the Python VM (src/cardlang/pyvm/vm.py),
which executes exactly what the C VM does, and stops where asked:
- at breakpoints in `.card` files, through the image's line table (IMG-10, src/cardlang/bytecode/debuginfo.py);
- at breakpoints on scenario lines, before that step;
- when a trap happens, before the VM cleans up, so the frames are still there (exception filter `traps`);
- when an `expect` fails (exception filter `expect`).

Stepping is by statement: step over, step in and step out compare frame pointers. The call stack is read from the
frames' saved return addresses and frame pointers (BC-22), with the scenario step as the bottom frame. Variables
are the parameters and locals in scope, the globals, and the elements and fields of arrays, views and structs.

The adapter itself knows the protocol and the VM: breakpoints in `.card` files, stepping, frames and values. What a
session runs is its driver's business:
- the scenario driver runs a scenario file;
- the card driver serves a card file's card to the virtual smart card reader vpcd (src/cardlang/card/README.md), so
  real host software sends the commands, and a breakpoint stops the card in the middle of one. Its bottom frame is
  the command in progress; the exception filter "Each command" stops before an applet sees a command; the custom
  requests tap, remove and insert take the card out of the reader and put it back.

Launch arguments, for a scenario: {"scenario": path, "program": project directory or .card file (default: the
scenario's directory), "stopOnEntry": bool}. For a card: {"card": card file, "state": state file (default: the card
file's), "noState": bool, "host": vpcd's host, "port": vpcd's port, "stopOnEntry": bool}.
Run with: uv run cardlang-dap
"""
import sys, os, struct, pathlib, threading, traceback
from cardlang import jsonrpc
from cardlang.pyvm import vm
from cardlang.bytecode import debuginfo, isa

THREAD = 1
REGION = {"STACK": vm.STACK, "PERSISTENT": vm.PERSISTENT, "SESSION": vm.SESSION, "CONST": vm.CONST}

class Abort(Exception):
    """Raised in the runner thread to end the session."""

class LaunchError(Exception):
    """A session that can't start: the message for VS Code, and diagnostics for the Debug Console."""
    def __init__(self, message, details=()):
        super().__init__(message); self.details = list(details)

class ScenarioDriver:
    """A session that runs a scenario file against one applet. Its scenario lines take breakpoints too, which stop
    before that step, and its bottom frame is the scenario step that is running."""

    def __init__(self, adapter, a):
        from cardlang import cli as clc
        from cardlang.harness import backends
        from cardlang.front import diagnose
        self.adapter = adapter
        self.scenario = pathlib.Path(a["scenario"]).resolve()
        given = a.get("program") or str(self.scenario.parent)
        paths = given if isinstance(given, list) else [given]
        prog = clc.Program([str(pathlib.Path(p).resolve()) for p in paths])
        prog.files = [f.resolve() for f in prog.files]
        ds = diagnose.check(prog.files, prog.binding, prog.kind)
        if ds:
            raise LaunchError("the program does not compile: " + diagnose.format_diagnostic(ds[0]),
                              [diagnose.format_diagnostic(d) for d in ds])
        self.program = prog
        self.card = backends.build("pyvm", prog.files, prog.binding)
        self.line = 0                   # the scenario line that is running

    @staticmethod
    def owns(path):
        """Whether breakpoints in this file are the driver's, not code breakpoints."""
        return path.endswith((".scenario", "scenario.txt")) or path.endswith(".txt")

    def run(self):
        """Run the scenario; return the exit status."""
        from cardlang.harness import scenario
        from cardlang import cli as clc
        ad = self.adapter
        def before(lineno, step_name, words):
            self.line = lineno; ad.where = None
            if lineno in ad.scenario_breaks or ad.mode == "entry": ad.stop("breakpoint" if ad.mode != "entry" else "entry")
        def trace(lineno, step_name, words, outcome):
            if step_name == "expect":
                _, want, got = outcome
                ad.out(f"{self.scenario.name}:{lineno}: {'ok  ' if want == got else 'FAIL'} expect {' '.join(words)}"
                       + ("" if want == got else f"  (got {got})"))
                if want != got and "expect" in ad.filters: ad.stop("exception", None, f"expect failed: got {got}")
            else:
                res = clc.describe(outcome)
                if outcome and outcome[0] == "trap" and self.card.trap_position():
                    f, l = self.card.trap_position(); res += f" at {pathlib.Path(f).name}:{l}"
                ad.out(f"{self.scenario.name}:{lineno}: {step_name} {' '.join(words)[:60]}" + (f"  -> {res}" if res else ""))
        failed = scenario.run_scenario(self.card, self.scenario.read_text(encoding="utf-8"), trace, before)
        ad.out(f"{self.scenario.name}: " + ("passed" if failed is None else "FAILED, " + failed) + " (pyvm)")
        return 0 if failed is None else 1

    def applets(self):
        """The applets the session runs: (name, VM card)."""
        return [(self.program.name or "applet", self.card)]

    def bottom_frame(self):
        return {"id": 1000, "name": "scenario step", "line": self.line, "column": 1,
                "source": {"name": self.scenario.name, "path": str(self.scenario)}}

class CardDriver:
    """A session that serves a card file's card to vpcd. Each applet runs on the Python VM. The commands come from
    whatever host software talks to the reader; the session ends when VS Code stops it."""

    def __init__(self, adapter, a):
        from cardlang.card import card as cards, state
        from cardlang.harness import backends
        self.adapter = adapter
        self.file = pathlib.Path(a["card"]).resolve()
        try:
            self.vc = cards.load(self.file, "pyvm")
        except (cards.CardFileError, backends.BuildError) as e:
            raise LaunchError(f"the card can't be built: {e}") from None
        self.vc.seed(os.urandom(32))
        path = None if a.get("noState") else (pathlib.Path(a["state"]).resolve() if a.get("state") else self.vc.state_file)
        try:
            results = self.vc.open(path)
        except state.StateError as e:
            raise LaunchError(str(e)) from None
        self.state, self.installs = path, results
        self.host, self.port = a.get("host", "localhost"), int(a.get("port", 35963))
        self.link = None
        self.command = None             # the APDU being handled, or None between commands

    owns = staticmethod(lambda path: False)

    def applets(self):
        names = [a.name for a in self.vc.applets]
        return [(a.name if names.count(a.name) == 1 else f"{a.name} {a.aid.hex().upper()}", a.backend)
                for a in self.vc.applets]

    def run(self):
        from cardlang.card import vpcd
        ad = self.adapter
        for name, outcome in self.installs:
            if outcome[0] != "ok": ad.out(f"{name} did not install: {outcome}", "stderr")
        for a in self.vc.applets:
            ad.out(f"{a.name:12} AID {a.aid.hex(' ').upper()}" + ("" if a.installed else "  (not installed)"))
        ad.out(f"state: {self.state} (it holds private keys in the clear: test keys only)" if self.state else
               "state: none, nothing is kept")
        names = {vpcd.POWER_OFF: "power off", vpcd.POWER_ON: "power on", vpcd.RESET: "reset", vpcd.GET_ATR: "ATR"}
        def trace(direction, data):
            if direction == "*": ad.out(names.get(data[0], f"control {data[0]:02X}")); return
            ad.out(f"{direction} {data.hex(' ').upper()}")
            if direction == ">":
                self.command = bytes(data)
                if "commands" in ad.filters or ad.mode == "entry":
                    selected = self.vc.selected
                    target = next((t for t in ad.targets if selected and t.card is selected.backend), None)
                    ad.stop("exception" if ad.mode != "entry" else "entry", None,
                            f"command {data[:4].hex(' ').upper()}", target)
            else:
                self.command = None
        self.vc.log = lambda text: ad.out(f"  {text}")
        self.link = vpcd.Link(self.vc, self.host, self.port, log=ad.out, trace=trace)
        self.link.serve()
        return 0

    def stop(self):
        if self.link: self.link.stop()

    def tap(self, what):
        """tap, remove or insert, on the link: tap takes a second, so it runs on a thread of its own."""
        if self.link is None: return False
        if what == "tap": threading.Thread(target=self.link.tap, daemon=True).start()
        elif what == "remove": self.link.remove()
        elif what == "insert": self.link.insert()
        else: return False
        return True

    def bottom_frame(self):
        name = f"command {self.command.hex(' ').upper()}" if self.command else "waiting for a command"
        return {"id": 1000, "name": name[:80], "line": 0, "column": 0, "presentationHint": "label"}

def addr(region, off): return (region << 29) | off

class Target:
    """One applet being debugged: its VM card, its debug information, the code offsets where statements start, and
    the code breakpoints set in it."""
    def __init__(self, name, card):
        self.name, self.card = name, card
        self.info = debuginfo.DebugInfo.of(card.image)
        self.row_offsets = {off for off, _, _ in self.info.lines}
        self.code_breaks = set()

class Adapter:
    def __init__(self, channel):
        self.ch = channel; self.seq = 1
        self.breakpoints = {}          # normalised .card path -> {line: [(Target, code offset)]}
        self.scenario_breaks = set()   # scenario line numbers
        self.targets = []              # the applets, one Target each
        self.by_ctx = {}               # id of an applet's VM context -> its Target
        self.target = None             # the applet that stopped, or the first one
        self.filters = {"traps", "expect"}
        self.resume = threading.Event(); self.mode = "run"; self.start_fp = 0; self.skip_pc = None
        self.paused = False; self.aborted = False; self.where = None; self.driver = None
        self.refs = {}; self.args = {}; self.step_target = None
        self.bp_ids = {}               # (path, requested line) -> breakpoint id, so later resolution can update it

    @property
    def info(self):
        """The debug information of the applet that stopped."""
        return self.target.info if self.target else None

    # ---------------------------------------------------------------- protocol
    def send(self, m):
        m["seq"] = self.seq; self.seq += 1; self.ch.write(m)

    def respond(self, req, body=None, ok=True, message=None):
        m = {"type": "response", "request_seq": req["seq"], "command": req["command"], "success": ok}
        if body is not None: m["body"] = body
        if message: m["message"] = message
        self.send(m)

    def event(self, name, body=None):
        m = {"type": "event", "event": name}
        if body is not None: m["body"] = body
        self.send(m)

    def out(self, text, category="console"):
        self.event("output", {"category": category, "output": text + "\n"})

    # ---------------------------------------------------------------- requests
    def handle(self, req):
        cmd, a = req.get("command"), req.get("arguments") or {}
        if cmd == "initialize":
            self.respond(req, {"supportsConfigurationDoneRequest": True, "supportsEvaluateForHovers": True,
                               "supportsTerminateRequest": True,
                               "exceptionBreakpointFilters": [
                                   {"filter": "traps", "label": "Traps", "default": True},
                                   {"filter": "expect", "label": "Failed expectations", "default": True},
                                   {"filter": "commands", "label": "Each command", "default": False,
                                    "description": "On a card: stop when a command arrives, before an applet sees it"}]})
            self.event("initialized")
        elif cmd == "launch": self.launch(req, a)
        elif cmd == "setBreakpoints": self.respond(req, {"breakpoints": self.set_breakpoints(a)})
        elif cmd == "setExceptionBreakpoints": self.filters = set(a.get("filters", [])); self.respond(req, {})
        elif cmd == "configurationDone":
            self.respond(req); threading.Thread(target=self.run, daemon=True).start()
        elif cmd == "threads":
            self.respond(req, {"threads": [{"id": THREAD, "name": "card" if isinstance(self.driver, CardDriver) else "applet"}]})
        elif cmd == "stackTrace":
            frames = self.frames(); self.respond(req, {"stackFrames": frames, "totalFrames": len(frames)})
        elif cmd == "scopes": self.respond(req, {"scopes": self.scopes(a["frameId"])})
        elif cmd == "variables": self.respond(req, {"variables": self.variables(a["variablesReference"])})
        elif cmd == "evaluate": self.evaluate(req, a)
        elif cmd in ("continue", "next", "stepIn", "stepOut"):
            self.go({"continue": "run", "next": "over", "stepIn": "in", "stepOut": "out"}[cmd])
            self.respond(req, {"allThreadsContinued": True} if cmd == "continue" else None)
        elif cmd == "pause": self.mode = "pause"; self.respond(req)
        elif cmd in ("tap", "remove", "insert"):
            ok = hasattr(self.driver, "tap") and self.driver.tap(cmd)
            self.respond(req, ok=ok, message=None if ok else "only a card session has a card to tap")
        elif cmd in ("disconnect", "terminate"):
            self.aborted = True; self.resume.set()
            if hasattr(self.driver, "stop"): self.driver.stop()
            self.respond(req)
            if cmd == "disconnect": self.finish(0)
            else: self.event("terminated")
        else: self.respond(req, ok=False, message=f"not supported: {cmd}")

    def finish(self, status):
        sys.stdout.flush(); sys.stderr.flush(); os._exit(status)

    # ---------------------------------------------------------------- launching
    def launch(self, req, a):
        self.args = a
        try:
            self.driver = self.make_driver(a)
            self.targets = [Target(name, card) for name, card in self.driver.applets()]
            self.by_ctx = {id(tg.card.ctx): tg for tg in self.targets}
            self.target = self.targets[0]
        except LaunchError as e:
            for d in e.details: self.out(d, "stderr")
            self.respond(req, ok=False, message=str(e)); return
        except Exception as e:
            self.respond(req, ok=False, message=f"launch failed: {e}"); self.out(traceback.format_exc(), "stderr"); return
        self.mode = "entry" if a.get("stopOnEntry") else "run"
        self.respond(req)
        for path in list(self.breakpoints):                     # set before the program was built: verify them now
            for bp in self.resolve(path): self.event("breakpoint", {"reason": "changed", "breakpoint": bp})

    def make_driver(self, a):
        """The driver for a launch request's arguments: a card file's card, or a scenario."""
        return CardDriver(self, a) if a.get("card") else ScenarioDriver(self, a)

    def set_breakpoints(self, a):
        path = a["source"].get("path", ""); lines = [b["line"] for b in a.get("breakpoints", [])]
        key = os.path.normcase(os.path.abspath(path))
        if ScenarioDriver.owns(key):
            self.scenario_breaks = set(lines)
            return [{"verified": True, "line": l} for l in lines]
        for hits in self.breakpoints.get(key, {}).values():                      # the file's old ones
            for tg, off in hits: tg.code_breaks.discard(off)
        self.breakpoints[key] = {l: [] for l in lines}
        return self.resolve(key)

    def resolve(self, key):
        """Map a file's breakpoint lines to code offsets, in every applet built from that file. A line with no
        statement moves to the next one that has."""
        result = []
        for hits in self.breakpoints[key].values():
            for tg, off in hits: tg.code_breaks.discard(off)
        new = {}
        for line in list(self.breakpoints[key]):
            if not self.targets:
                bid = self.bp_ids.setdefault((key, line), len(self.bp_ids) + 1)
                result.append({"id": bid, "verified": False, "line": line, "message": "the program is not built yet"})
                new[line] = []; continue
            actual, hits = line, []
            for l in range(line, line + 20):
                hits = [(tg, off) for tg in self.targets for off in tg.info.offsets(key, l)]
                if hits: actual = l; break
            new[line] = hits
            for tg, off in hits: tg.code_breaks.add(off)
            bid = self.bp_ids.setdefault((key, line), len(self.bp_ids) + 1)
            result.append({"id": bid, "verified": True, "line": actual} if hits else
                          {"id": bid, "verified": False, "line": line, "message": "no statement here"})
        self.breakpoints[key] = new
        return result

    # ---------------------------------------------------------------- running
    def run(self):
        orig_step, orig_cleanup = vm.step, vm.cleanup_after_trap
        def step(ctx, name, ops, next_pc, natives):
            self.check(ctx); return orig_step(ctx, name, ops, next_pc, natives)
        def cleanup(ctx, natives):
            if "traps" in self.filters:
                import sys as _s
                kind = _s.exc_info()[1].kind if isinstance(_s.exc_info()[1], vm.Trap) else "trap"
                self.stop("exception", ctx, f"trap {kind}")
            return orig_cleanup(ctx, natives)
        vm.step, vm.cleanup_after_trap = step, cleanup
        try:
            status = self.driver.run()
        except Abort:
            status = 1
        except Exception:
            self.out(traceback.format_exc(), "stderr"); status = 1
        finally:
            vm.step, vm.cleanup_after_trap = orig_step, orig_cleanup
        self.event("exited", {"exitCode": status}); self.event("terminated")

    def check(self, ctx):
        """Before each instruction: stop if a breakpoint, a step or a pause asks for it."""
        tg = self.by_ctx.get(id(ctx))
        if tg is None: return                                              # not an applet of this session
        pc = ctx.pc
        if self.skip_pc is not None:
            if pc == self.skip_pc and ctx.fp == self.start_fp and tg is self.step_target: return   # where we stopped
            self.skip_pc = None
        if pc in tg.code_breaks: self.stop("breakpoint", ctx); return
        m = self.mode
        if m == "pause" or m == "entry": self.stop("pause" if m == "pause" else "entry", ctx); return
        if pc not in tg.row_offsets: return
        if self.step_target is not None and tg is not self.step_target: return   # a step stays in its applet
        if m == "in" or (m == "over" and ctx.fp <= self.start_fp) or (m == "out" and ctx.fp < self.start_fp):
            self.stop("step", ctx)

    def stop(self, reason, ctx=None, text=None, target=None):
        """Stop and wait for VS Code. ctx is the VM that stopped, or None for a stop between commands or steps,
        which then shows target's globals (by default, the applet that stopped last)."""
        self.where = (ctx.pc, ctx.fp) if ctx is not None else None
        if ctx is not None: self.target = self.by_ctx.get(id(ctx), self.target)
        elif target is not None: self.target = target
        self.ctx = ctx if ctx is not None else self.target.card.ctx
        self.refs = {}; self.paused = True; self.resume.clear()
        body = {"reason": reason, "threadId": THREAD, "allThreadsStopped": True}
        if text: body["text"] = text; body["description"] = text
        self.event("stopped", body)
        self.resume.wait()
        self.paused = False
        if self.aborted: raise Abort()

    def go(self, mode):
        self.mode = mode
        if self.where is not None:
            self.start_fp = self.where[1]; self.skip_pc = self.where[0]; self.step_target = self.target
        else:                                                                  # from a scenario step: any frame
            self.start_fp = 1 << 30; self.skip_pc = None; self.step_target = None
        self.resume.set()

    # ---------------------------------------------------------------- the stack
    def frames(self):
        out = []
        if self.where is not None:
            ctx = self.ctx; pc, fp = self.where; k = 0
            while True:
                fn = self.info.function_at(pc)
                pos = self.info.position(pc if k == 0 else max(pc - 1, 0))
                name = self.info.functions[fn] if fn < len(self.info.functions) else f"f{fn}"
                if len(self.targets) > 1: name = f"{self.target.name}: {name}"
                frame = {"id": k, "name": name, "line": pos[1] if pos else 0, "column": 1}
                if pos: frame["source"] = {"name": pathlib.Path(pos[0]).name, "path": str(pathlib.Path(pos[0]).resolve())}
                out.append(frame); self.frame_state = getattr(self, "frame_state", {}); self.frame_state[k] = (fn, pc, fp)
                ret_pc, caller_fp = struct.unpack_from("<II", ctx.stack, fp)
                if ret_pc == vm.RET_NONE or k > 64: break
                pc, fp = ret_pc, caller_fp; k += 1
        out.append(self.driver.bottom_frame())
        return out

    def scopes(self, frame_id):
        if frame_id == 1000 or frame_id not in getattr(self, "frame_state", {}):
            return [{"name": "Globals", "variablesReference": self.ref(("globals",)), "expensive": False}]
        return [{"name": "Locals", "variablesReference": self.ref(("locals", frame_id)), "expensive": False},
                {"name": "Globals", "variablesReference": self.ref(("globals",)), "expensive": False}]

    def ref(self, what):
        n = len(self.refs) + 1; self.refs[n] = what; return n

    # ---------------------------------------------------------------- values
    def size(self, t):
        ty = self.info.types[t]
        if ty[0] == "int": return isa.WIDTH[ty[1]]
        if ty[0] == "bool": return 1
        if ty[0] == "enum": return 1 if len(ty[2]) <= 256 else 2
        if ty[0] == "struct": return sum(self.size(ft) for _, ft, _ in ty[2])
        if ty[0] == "array": return ty[2] * self.size(ty[1])
        return 8

    def value(self, name, a, t, length=None):
        """A DAP variable for the value of type t at address a (or the view a, length)."""
        ty = self.info.types[t]; tn = self.info.type_name(t)
        v = {"name": name, "type": tn, "variablesReference": 0}
        try:
            if ty[0] == "int":
                x = vm.load_scalar(self.ctx, a, isa.TYPES[ty[1]])
                if ty[1].startswith("i") and x >= 1 << (8 * isa.WIDTH[ty[1]] - 1): x -= 1 << (8 * isa.WIDTH[ty[1]])
                v["value"] = str(x) if abs(x) < 10 else f"{x} (0x{x & 0xFFFFFFFF:x})"
            elif ty[0] == "bool": v["value"] = "true" if vm.read(self.ctx, a, 1)[0] else "false"
            elif ty[0] == "enum":
                o = int.from_bytes(vm.read(self.ctx, a, self.size(t)), "little")
                v["value"] = f"{ty[1]}.{ty[2][o]}" if o < len(ty[2]) else f"{ty[1]}({o})"
            elif ty[0] == "struct":
                v["value"] = f"{ty[1]} {{…}}"; v["variablesReference"] = self.ref(("struct", a, t))
            else:
                elem = ty[1]; n = ty[2] if ty[0] == "array" else length
                es = self.size(elem); shown = vm.read(self.ctx, a, min(n, 16) * es) if es == 1 else b""
                preview = " ".join(f"{b:02x}" for b in shown) + (" …" if n > 16 else "") if es == 1 else ""
                v["value"] = f"[{n}] {preview}".rstrip(); v["indexedVariables"] = n
                v["variablesReference"] = self.ref(("elements", a, elem, n))
        except Exception as e:
            v["value"] = f"<unreadable: {e}>"
        return v

    def variables(self, ref):
        what = self.refs.get(ref)
        if what is None: return []
        if what[0] == "locals":
            fn, pc, fp = self.frame_state[what[1]]
            out = []
            for var in self.info.variables(fn, pc):
                if not var["param"] and not (var["start"] <= pc < var["end"]): continue
                cell = addr(vm.STACK, fp + var["offset"])
                if var["kind"] == "frame": out.append(self.value(var["name"], cell, var["type"]))
                elif var["kind"] == "ref":
                    out.append(self.value(var["name"], vm.load_scalar(self.ctx, cell, isa.TYPES["u32"]), var["type"]))
                elif var["kind"] == "view":
                    base = vm.load_scalar(self.ctx, cell, isa.TYPES["u32"]); n = vm.load_scalar(self.ctx, cell + 4, isa.TYPES["u32"])
                    out.append(self.value(var["name"], base, var["type"], n))
                else:
                    e = vm.load_scalar(self.ctx, cell, isa.TYPES["u32"])
                    out.append({"name": var["name"], "value": f"error 0x{e:08x}", "type": "error", "variablesReference": 0})
            return out
        if what[0] == "globals":
            out = []
            for g in self.info.globals:
                if g["kind"] == "const-scalar":
                    ty = self.info.types[g["type"]]
                    val = f"{ty[1]}.{ty[2][g['offset']]}" if ty[0] == "enum" else ("true" if g["offset"] else "false") if ty[0] == "bool" else str(g["offset"])
                    out.append({"name": g["name"], "value": val, "type": self.info.type_name(g["type"]), "variablesReference": 0})
                else:
                    region = {"persistent": vm.PERSISTENT, "session": vm.SESSION, "const": vm.CONST}[g["kind"]]
                    v = self.value(g["name"], addr(region, g["offset"]), g["type"])
                    v["presentationHint"] = {"attributes": ["readOnly"]} if g["kind"] == "const" else {}
                    out.append(v)
            return out
        if what[0] == "struct":
            _, a, t = what; ty = self.info.types[t]
            return [self.value(f, a + off, ft) for f, ft, off in ty[2]]
        if what[0] == "elements":
            _, a, elem, n = what; es = self.size(elem)
            return [self.value(f"[{i}]", a + i * es, elem) for i in range(min(n, 4096))]
        return []

    def evaluate(self, req, a):
        """Hover and watch: a variable's name, looked up in the frame, then the globals."""
        name = a.get("expression", "").strip(); fid = a.get("frameId")
        pools = []
        if fid is not None and fid in getattr(self, "frame_state", {}): pools.append(self.variables(self.ref(("locals", fid))))
        pools.append(self.variables(self.ref(("globals",))))
        for pool in pools:
            for v in pool:
                if v["name"] == name:
                    self.respond(req, {"result": v["value"], "type": v.get("type"), "variablesReference": v["variablesReference"]}); return
        self.respond(req, ok=False, message=f"not a variable here: {name}")

    # ---------------------------------------------------------------- main loop
    def serve(self):
        q = jsonrpc.reader_thread(self.ch)
        while True:
            m = q.get()
            if m is None: self.finish(0)
            if m.get("type") != "request": continue
            try: self.handle(m)
            except Exception as e:
                self.respond(m, ok=False, message=f"{type(e).__name__}: {e}"); self.out(traceback.format_exc(), "stderr")

def main():
    """The `cardlang-dap` command."""
    Adapter(jsonrpc.Channel()).serve()

if __name__ == "__main__":
    main()
