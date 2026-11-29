# TL4 — Debugging the applets on a virtual card: detailed sub-plan

Planned 2026-11-29, at the user's request, on the branch `virtual-card-reader`, after TL3. TL3 put applets behind a real smart card reader, where real host software talks to them. TL4 lets the VS Code extension debug them there. A user opens a card file and presses F5, goes to webauthn.io in a browser, does something, and a breakpoint in the FIDO2 applet stops the card in the middle of the browser's command. The stack, the variables and the persistent state are all there to read.

**Why it's worth it.** Real hosts send what scenarios don't. Windows probes a PIV card as soon as it's inserted, OpenSC reads objects in its own order, and a browser's CTAP flow has its own options. So far `--trace` is the only window into that. A debugger stopped inside the command that a real host sent shows why the applet answered as it did.

## 1. Decisions

| # | Question | Decision |
|---|---|---|
| D1 | How the extension recognises a card file | **By its content.** A `.json` file whose top level has an `applets` list of `{program, aid}` entries is a card file. Nothing is renamed |
| D2 | Debugging, and running without it | **Both.** A card file gets *Debug Card* (F5, with breakpoints in the applets) and *Run Card* (`clc card` in a terminal, as today) |
| D3 | Tapping the card during a session | **A command and a status bar button.** *CardLang: Tap Card*, plus *Remove Card* and *Insert Card*, and a status bar button while a card session runs, debugged or not |

## 2. What exists

| Part | What it does now | What TL4 needs |
|---|---|---|
| The debug adapter (`src/cardlang/dap/adapter.py`) | Runs one scenario against one applet on the Python VM. It patches `vm.step` to stop at breakpoints and steps, stops at traps before the VM cleans up, and pauses its runner thread with an event while VS Code reads the stopped VM. The bottom frame is the scenario step | A second kind of session, serving a card. Several applets, each with its own VM and debug information, so breakpoints, frames and variables have to be mapped to the right applet. The bottom frame becomes the APDU being handled |
| The virtual card (`src/cardlang/card/`) | `VirtualCard`, card and state files, and the vpcd link with `remove()`, `insert()` and `tap()` | Nothing new: the adapter runs the card and the link on its runner thread |
| The extension (`editors/vscode/`) | Debugs a scenario (F5, *Debug Scenario*), with launch configurations for the `cardlang` type | Recognising card files, *Debug Card* and *Run Card*, the tap commands and the status bar button |

The Python VM runs every debugged applet, as it does for scenarios. The C VM has no debug hook.

## 3. The design

**The adapter.** Its session logic splits into two drivers behind one interface:
- **the scenario driver,** what runs today, unchanged in behaviour;
- **the card driver,** which builds the card file's card on the Python VM, opens its state file, and serves it to vpcd with `vpcd.Link` on the runner thread. When a host sends an APDU, `VirtualCard.transmit` runs the applet in that thread, so a breakpoint stops the card in the middle of the host's command, and the host waits for the answer.

**Several applets.** Each applet has its own VM context and its own debug information.
- **Breakpoints:** a breakpoint in a `.card` file resolves against the applet whose program contains that file. The table of code breakpoints is kept per applet.
- **Stops:** the patched `vm.step` finds the applet from the VM context it runs on.
- **Frames, scopes and variables** use that applet's debug information. The applet's name is on its frames, as `fido2: ctap`.
- **The bottom frame** is the command: the applet it went to, and the APDU's bytes.

**What the card session shows.**
- The Debug Console gets the card's log: connecting to vpcd, power on and off, each APDU and its answer (as `--trace` prints them), and the source line of any trap.
- An exception filter *Each command*, off by default, stops when a command arrives, before the applet runs. *Traps* is on by default, as for scenarios.
- Custom requests `tap`, `remove` and `insert` reach the link.

**Launch arguments** for a card: `{"type": "cardlang", "request": "launch", "card": "<card file>"}`, with optional `"state"` (a state file other than the card file's), `"noState"`, `"port"` and `"host"`. The random generator is seeded from the operating system, as `clc card` does.

**The extension.**
- **Card files:** when the active editor is a JSON file, the extension parses it and sets a context key, `cardlang.isCardFile`.
- **Editor title buttons** on a card file: *Debug Card* and *Run Card*. F5 on a card file debugs it.
- **Run Card** opens a terminal running `clc card` on the file, through the same toolchain lookup as the other commands, so Enter in that terminal taps the card as it does today.
- **Tapping:** *CardLang: Tap Card*, *Remove Card* and *Insert Card* send the custom request to a card being debugged, or the word to the Run Card terminal.
- **The status bar** shows a *Tap card* button while either kind of card session runs.

## 4. The open question: hosts that stop waiting

While the applet is stopped at a breakpoint, the host is waiting for an answer, and a host may give up:
- a browser's WebAuthn request has a timeout, often a minute or two, set by the website;
- Windows' smart card stack, or pcscd, may treat a card that doesn't answer as broken and reset it.

So the plan measures before it promises anything. On Windows and on Linux, step 6 records what each host does when the card is stopped for 10 seconds, a minute, and five minutes. The documentation then says what to expect. When a host gives up, the answer to its command is lost and the session goes on. Nothing in ISO 7816 or vpcd's protocol lets the card ask for more time. CTAP's keep-alive over NFC could, but the FIDO2 example doesn't implement it, and adding it is outside this plan.

## 5. The work

1. **The adapter's drivers.** Split the scenario logic out of the adapter without changing what it does. `dap_check.py` must pass untouched.
2. **Several applets.** Per-applet debug information, breakpoints and contexts, and frames named after their applet. Checked first with the scenario driver, which has one applet, so nothing changes, and then by step 3.
3. **The card driver.** The launch arguments, the card on its runner thread, the Debug Console log, *Each command*, and the `tap`, `remove` and `insert` requests. `dap_check.py` gains a card session against a stand-in vpcd. It moves out of `card_check.py` into a small shared module for the tests. The checks:
   - a breakpoint in the echo applet stops when the stand-in sends a command, with the APDU as the bottom frame;
   - the variables read correctly, and after continuing, the stand-in gets its answer;
   - a breakpoint in the second applet resolves against that applet;
   - a trap stops at its line;
   - *Each command* stops before the applet runs;
   - `tap` closes the connection and opens a new one.
4. **The extension.** Recognising card files, the buttons, F5, *Run Card*, the tap commands and the status bar button. `check_extension.py` covers the new commands and contributions.
5. **Documentation.**
   - **The extension's README:** a short part on debugging a card, in the style of its rewrite.
   - **DEVELOPMENT.md:** the card driver.
   - **The card README:** debugging a card.
   - **The guide:** chapter 7's *Talking to real software* gains a line on debugging, and chapter 9's *The debugger, in full* a short paragraph.
6. **By hand, with the user.**
   - **On Windows:** F5 on `examples/security-key.json`, a breakpoint in the FIDO2 applet's `make_credential`, and a passkey registration on webauthn.io stops there, with its variables readable. Then continue, and registration completes, if the browser is still waiting (§4).
   - **Timeouts:** the host measurements of §4.
   - **On Linux, in CI or by hand:** the same with python-fido2.
7. **Release** the extension as 0.3.0 (a new capability), through the tag-and-release workflow.

Each step ends with `run_checks` passing, and is committed on its own when the user asks.

## 6. Risks

- **Hosts that give up** while the card is stopped (§4). The answer is to measure and document. It isn't a design change.
- **Windows' own probing.** Windows reads a PIV card as soon as it's inserted, so a breakpoint in the PIV applet may stop on Windows' probe before the user's own software runs. *Each command* and the APDU frame make it clear who sent what. Disabling the breakpoint while inserting the card is the workaround.
- **Thread safety.** The VS Code requests arrive on the adapter's main thread while the card runs on its runner thread, as they do for scenarios now. The tap requests touch only the link's events, which are thread-safe.

## 7. Progress

**Step 1 done 2026-11-29.** The adapter's scenario logic is now `ScenarioDriver` in `src/cardlang/dap/adapter.py`: building the program, which files take driver breakpoints (`owns`), running the scenario with its `before` and `trace` hooks, and the bottom frame. A failed build raises `LaunchError`, with the diagnostics for the Debug Console. The adapter keeps the protocol and the VM side, and asks its driver for the rest. `dap_check.py` passes unchanged (16 checks), and a launch whose program doesn't compile still reports the first error to VS Code and each diagnostic to the Debug Console.

**Step 2 done 2026-11-29.** The adapter debugs several applets.
- **Targets:** each applet is a `Target` in `src/cardlang/dap/adapter.py`, with its VM card, its debug information, its statement offsets and its own code breakpoints. The driver lists its applets with `applets()`, and the scenario driver has one.
- **Breakpoints:** a breakpoint in a `.card` file resolves in every applet built from that file.
- **Stops:** the patched `vm.step` finds the target from the VM context it runs on, and a stop makes that applet the current one for frames, scopes and values. A step stays in the applet it started in.
- **Frames** carry the applet's name when there's more than one, as `fido2: ctap`.
- **Drivers:** `launch` gets its driver from `make_driver`, which the card driver will use.

`dap_check.py` keeps its 16 checks and gains 6, with an in-process adapter and a driver of the check's own, over two copies of the echo applet.

**Step 3 done 2026-11-29.** `CardDriver` in `src/cardlang/dap/adapter.py` takes `{"card": file}`, with optional `state`, `noState`, `host`, `port` and `stopOnEntry`.
- **Building:** it builds the card on the Python VM, seeds it from the operating system, and opens the state file, then serves the card with `vpcd.Link` on the runner thread.
- **The Debug Console** gets the applets, the state file, and the link's connection events. It also gets each APDU and response, and the card's log, with the source line of any trap.
- **Frames:** the bottom frame is the command in progress, or "waiting for a command". Applets that share a name are told apart by their AIDs.
- **Each command,** a new exception filter that's off by default, stops before an applet sees a command. `stopOnEntry` stops at the first command.
- **Requests:** the custom requests `tap`, `remove` and `insert` reach the link. `disconnect` and `terminate` stop it.
- **The thread** is called "card".

The stand-in vpcd is now `tests/standin_vpcd.py`, shared by `card_check.py` and `dap_check.py`. The echo applet gained INS 07, which traps when P1 is FF. `dap_check.py` gains a card session against the stand-in, playing the host, with 11 checks:
- a breakpoint stops the second applet in the middle of the host's command, with the command as the bottom frame and the locals readable;
- after continuing, the host gets its answer;
- Each command stops before the applet runs;
- a trap stops at its line, and the host gets `6F00`;
- `tap` takes the card out and puts it back.

**Step 4 built 2026-11-29.** The extension recognises a card file by its content: a `.json` file whose top level lists applets, each with a `program` and an `aid`. That sets the context key `cardlang.isCardFile` for the active editor.
- **Buttons:** a card file gets *Debug Card* and *Run Card* in the editor title and the command palette. F5 runs *Debug Card*, through a keybinding limited to card files, not by declaring the debugger for every JSON file.
- **Debug Card** starts a `cardlang` launch with `card`. Without a launch.json, F5's configuration provider also picks the card file in the editor. A launch configuration needs a `scenario` or a `card`, and the debugger contributes the card's attributes and a snippet.
- **Run Card** opens a terminal running `clc card` on the file, through the toolchain lookup, so Enter in it taps the card.
- **Tapping:** *Tap Card*, *Remove Card* and *Insert Card* send the custom request to a card being debugged, or the word to the Run Card terminal. While either runs, `cardlang.cardRunning` is set, and a status bar button, *Tap card*, is shown.

There's no activation event for JSON files, which would start the language server in any workspace with JSON. Card files sit in CardLang workspaces, which activate the extension. `check_extension.py` checks the launch attributes, that menus and the keybinding name contributed commands, and that the extension sets every context key a menu uses. The `.vsix` packages. Not yet tried in VS Code: that's the user's check in step 6.

**Step 6, on Windows (2026-11-29, by the user):** with the `.vsix` of step 4 installed, *Debug Card* on `examples/security-key.json` started the card. A passkey registration on webauthn.io stopped at a breakpoint in the FIDO2 applet, and after continuing, the passkey registered. The browser waited for the card while it was stopped, at least for as long as this pause lasted. Measuring the longer pauses of §4 is still to do.

**Step 5 done 2026-11-29.**
- **The extension's README:** the card commands join its commands table, and a short *Debugging a card* section says what happens, where the reader comes from, how to tap, and that a host may give up while the card is stopped.
- **DEVELOPMENT.md:** *Card files* explains how the pieces connect: the context keys, Debug Card and the card driver, Run Card's terminal, the tap requests, and why there's no JSON activation event.
- **The card README:** a paragraph on Run Card and Debug Card.
- **The guide:** chapter 7's *Talking to real software* gains a paragraph on Debug Card, and chapter 9's *The debugger, in full* gains one on debugging a card, with the Each command switch and the timing caveat.
- **The tests README:** the `dap_check.py` row covers the two-applet and card sessions.

The guide's style measure shows no new patterns.
