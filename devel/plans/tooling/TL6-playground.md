# TL6 — A playground on the guide's site

Planned 2026-12-13, at the user's request ("lets do 9"), from a list of work that needs no hardware. The user took every recommendation of §4 the same day (Q1 b, Q2 a, Q3 a, Q4 a, Q5 a then b, Q6 a).

## 1. The goal

A reader of the guide edits a CardLang program and its scenario in the browser, and runs them, with nothing installed. They see what `clc` would show: the compiler's diagnostics, each scenario step and its outcome, and the compiled image's figures (code, constants, stack, persistent and session bytes). Optionally, the bytecode too.

It serves the way the project presents itself first: a language and a VM for TF-M secure partitions. So the default example is a raw-binding service applet, such as the vault of chapter 1, not FIDO2. The figures and the bytecode are there because they show the VM's size, which is the point for that audience.

Everything runs in the reader's browser. There's no server, and nothing the reader types leaves the page, except in a share link they make themselves.

## 2. What exists, and why it fits

- **The toolchain is pure Python** apart from `cffi`, which only the C VM backends use. The front end, the compiler, the reference interpreter, the Python VM and the scenario runner import the standard library only (`sys`, `re`, `json`, `struct`, `hashlib`, `pathlib`…). `socket`, `threading` and `subprocess` belong to the card, the language server and the debugger, which the playground doesn't load.
- **It already ships without the repository.** `editors/vscode/bundle.py` makes `editors/vscode/toolchain/`, 700 KB laid out like the repository: the package, the grammar (Annex A), the rule index, the platform's declarations and catalogs. The playground loads the same bundle into Pyodide's in-memory file system, so `layout.at()` finds its files unchanged.
- **The guide already pairs programs and scenarios.** Its checked blocks (`<!-- check: program vault -->`, `<!-- check: scenario vault -->`) build a named program from its declarations across a chapter, and `tests/guidecheck.py` runs each scenario against the program as it stands at that point. The site's hook (`guide/hooks.py`) can attach that same program and scenario to each scenario block, so "Try it" opens the playground with exactly what the reader is looking at.
- **Speed:** a compile takes about a second under CPython, uv's start included (`clc build`: the echo applet 0.8 s, the device vault 2.3 s, FIDO2 1.1 s, measured 2026-12-13). Pyodide is typically a few times slower than CPython, which keeps small examples interactive. Its own first load is the slow part (§5).

## 3. The design

- **Engine:** Pyodide, in a Web Worker, so the page stays responsive while it compiles or runs; the VM's instruction budget (RTF-6) already ends a runaway loop.
- **A Python entry point,** `cardlang.playground`: program text, scenario text and options in; JSON out (diagnostics with line and column, the steps and their outcomes, the image's figures, the disassembly). Only this module knows the playground exists, and it is tested under CPython like the rest.
- **The page,** `guide/docs/playground.md` with its script: an editor for the program, one for the scenario, a Run button, and panels for diagnostics, output and figures. A menu of examples: the chapter 1 vault first, then others from the guide. A share link keeps the program and scenario, compressed, in the URL's fragment, which browsers don't send to the server.
- **"Try it" in the guide:** a button under each checked scenario block, opening the playground with that point's program and scenario.
- **Which VM:** the compiler and the Python VM, the path a device takes (compile, then run the image), so the figures and the bytecode are real. The reference interpreter stays out of the page.

## 4. Questions for the user

| # | Question | Options | Recommendation |
|---|---|---|---|
| Q1 | Where it lives | (a) a playground page only; (b) the page plus "Try it" on the guide's scenario blocks | **(b):** the guide's examples are where readers want to try things, and the program assembly already exists |
| Q2 | The editor | (a) CodeMirror 6, with a small CardLang mode of our own; (b) a plain text area, no highlighting | **(a),** loaded as modules from a CDN, with no build step in the repository |
| Q3 | Where Pyodide (about 10 MB, cached after the first visit) and CodeMirror come from | (a) a CDN (jsDelivr); (b) copied into the published site at build time | **(a):** nothing large in the repository or the site. The reader's browser then contacts the CDN, which the page says |
| Q4 | Show the bytecode | (a) yes, a disassembly panel next to the figures; (b) figures only | **(a):** it's the part that shows the VM, for the TF-M audience |
| Q5 | How it's checked | (a) `cardlang.playground` under CPython in `run_checks`, plus a check that every "Try it" carries a program that compiles; (b) also a headless browser in CI loading the page and running the vault (needs Node and Pyodide's npm package, or Playwright, in CI only) | **(a) now, (b) as the last step:** (a) covers the logic; (b) is the only check of the browser glue, and needs a new CI dependency, which you decide |
| Q6 | Share links | (a) yes, in the URL fragment; (b) no | **(a):** small, and no server sees the code |

## 5. Risks

- **First load:** Pyodide is about 10 MB, and starting it takes a few seconds even when cached. The page starts it in the background as soon as it opens, and says so while it loads.
- **Crypto speed:** the Python VM's crypto is the test-only P-256 in pure Python. An example that signs a lot may take seconds; the guide's examples sign little. FIDO2 stays out of the menu unless it runs well.
- **The toolchain changes under the page:** the bundle is built from the same commit as the site, like the `.vsix`, so the page and the guide never disagree.

## 6. Steps

1. **A trial:** Pyodide with the toolchain bundle, in the in-app browser, compiling and running the chapter 1 vault. Measures the first load, a compile and a scenario. Needs Pyodide from the CDN (Q3), so it waits for the answers.
2. **`cardlang.playground`,** and its checks under CPython.
3. **The page:** the worker, the editors, the panels, the examples, share links.
4. **"Try it":** `guide/hooks.py` attaches each scenario's program, and the guide check checks it.
5. **Publishing:** the site's workflow builds the bundle into the site, and the guide's index and README point to the playground.
6. **A browser check in CI,** if the user agrees (Q5 b).
7. **Figures:** first load, compile and run times, recorded here.

## 7. Progress

**Step 1, the trial, 2026-12-13.** Pyodide 0.27.7 from jsDelivr, in the in-app browser, with the toolchain bundle as a zip (277 KB): Pyodide loads in 1.8 s, the bundle unpacks in 0.03 s, and checking, compiling and running chapter 1's vault scenario takes 0.22 s together. Under CPython the same took longer, 1.8 s, most of it the toolchain's first import.

**Steps 2 to 5, 2026-12-13.**
- **`cardlang.playground`** (`src/cardlang/playground.py`): `run(program, scenario)` gives `clc`'s diagnostics, the device image's figures (and the debug information's size, which the listing's image has besides), `clc disasm`'s listing and `clc run`'s lines. The line `clc run` prints for a step moved to `scenario.trace_line`, which `clc`, the debug adapter and the playground share.
- **`tests/playground_check.py`**, in `run_checks`: the vault gives exactly `clc`'s lines, figures and listing; diagnostics at their positions; a failing expectation, a trap at its line, a step that can't be read, a binding in the first line; and every one of the guide's 16 scenarios passes in the playground.
- **`tests/guidecheck.py`**: the program assembly moved into `add_program` and `program_text`, and `examples(docs)` lists every scenario with its program, for the site.
- **The page** (`guide/docs/playground.md`, `javascripts/playground.js`, `javascripts/playground-worker.js`, styles in `cardlang.css`): Pyodide in a worker; two CodeMirror editors coloured from the VS Code grammars' word lists; Run and Ctrl+Enter; Output, Image and Bytecode tabs; clickable diagnostics; the guide's examples in a menu; share links in `#code=`, deflated. **Q3 changed in detail:** CodeMirror comes from esm.sh, not jsDelivr, since jsDelivr's frozen bundles load two copies of `@codemirror/state` (6.0.0 and 6.0.1), which CodeMirror refuses; esm.sh resolves every package's dependencies to one version. Pyodide stays on jsDelivr. The page says which CDN serves what.
- **"Try it in the playground"** under each checked scenario, from `guide/hooks.py`, as HTML (a Markdown link to `#example=…` made MkDocs report a missing anchor for each). The hook also writes `toolchain.zip`, `examples.json` and `language.json` next to the page.
- **Publishing:** `.github/workflows/guide.yml` runs `playground_check.py`, and also runs on changes to `bundle.py`, the specification and the platform files the bundle carries. The guide's introduction, its README and the repository's README point to the playground.
- **Seen working** in the in-app browser: the vault and the ISO 7816 example run (0.17 to 0.25 s), diagnostics, the tabs, a share link surviving a reload, "Try it" through Material's instant navigation, a `#` change, dark mode. Fixed on the way: `hidden` panels that Material's `pre` style showed, a `#` change that didn't load its example, the buttons' contrast in dark mode.

**Step 6, the browser check in CI, 2026-12-13,** after the user agreed to Playwright and the Chromium download. `playwright` is in a new dependency group, `browser` (not installed by a plain `uv sync`). `tests/playground_browser_check.py` builds the site into a temporary folder, serves it, and drives Chromium: Python starts, the first example's output is `cardlang.playground`'s line for line, the Image and Bytecode tabs, a typed error as a diagnostic from Ctrl+Enter that moves the cursor when clicked, a share link keeping an edit, **Try it** from chapter 1, and a clean console. All 12 passed the first time locally. `.github/workflows/guide.yml` runs it in a job of its own, `playground`, and publishing waits for it. It's not a `run_checks` row, since it needs the network and the browser group. The guide's README says how to run it.

**Step 7, figures:** Pyodide's first load 1.8 s from jsDelivr; a run 0.17 to 0.44 s in the in-app browser; `toolchain.zip` 279 KB, `examples.json` 53 KB. Full local run: 78 rows pass.
