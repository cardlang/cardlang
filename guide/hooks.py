"""MkDocs hooks for the guide.

A code block's title marks an example that is wrong on purpose: "Does not compile: CE-…" or
"Contains a bug" (tests/guidecheck.py enforces which blocks carry them). This hook gives those
titles a class, so the stylesheet can draw them as warnings rather than as file names.

The playground (docs/playground.md) runs the toolchain in the reader's browser. This hook gives it:
- "Try it in the playground" under each checked scenario, with the program as it stands there, which
  tests/guidecheck.py builds the same way and tests/playground_check.py runs;
- next to the page, in the built site: toolchain.zip, the toolchain bundle of editors/vscode/bundle.py, laid out
  like the repository; examples.json, those programs and scenarios; and language.json, the word lists of the
  VS Code grammars, which the page's editor colours as the extension does.

The vault's shell (docs/vault-shell.md) runs its firmware in QEMU in the reader's browser. Next to that page go device.js,
which starts it, and what ports/tfm/shell/browser/README.md builds, from the folder that CARDLANG_GUIDE_SHELL names.
Without the variable, the site builds all the same, and only the device on that page doesn't start. The page also gets its
own copy of the theme's search script. It has to come with the headers that sw.js adds, and WebKit asks a service worker
only for the scripts in its own folder.
"""

import importlib.util
import json
import os
import pathlib
import re
import shutil
import sys
import zipfile

from mkdocs.exceptions import PluginError

MARKS = {"Does not compile": "cl-fails", "Contains a bug": "cl-buggy"}
TITLE = re.compile(r'<span class="filename">(' + "|".join(map(re.escape, MARKS)) + r")")

ROOT = pathlib.Path(__file__).resolve().parents[1]
PLAYGROUND = "playground"
SHELL = "vault-shell"
SEARCH_WORKER = re.compile(r'"search": "\.\./assets/javascripts/workers/([^"/]+)"')
SHELL_FILES = ["qemu-system-arm.js", "qemu-system-arm.wasm", "vault-shell.hex", "state.gz", "start.txt",
               "licences-qemu.txt", "licences-firmware.txt"]
WORDS = re.compile(r"^\\b\(\?:([A-Za-z0-9_|]+)\)\\b$")
FENCE = re.compile(r"\s*(`{3,}|~{3,})")

sys.path.insert(0, str(ROOT / "tests"))
import guidecheck  # noqa: E402  (the guide's checks build the examples' programs)

from cardlang import layout  # noqa: E402

_examples = None


def examples(docs):
    """[{id, title, name, program, scenario, path, line}] for every checked scenario of the guide. The title, which the
    playground's menu shows, is the chapter and the nearest heading above the scenario, numbered where two are the
    same; it leaves out the program's name, which means little to a reader who hasn't read the chapters."""
    global _examples
    if _examples is None:
        _examples = []
        seen = {}                   # a title without its number -> how many examples have it so far
        for md, line, name, program, scenario in guidecheck.examples(pathlib.Path(docs)):
            lines = md.read_text(encoding="utf-8").split("\n")
            chapter = next((l[2:].strip() for l in lines if l.startswith("# ")), md.stem)
            if md.stem == "index":
                chapter = "Introduction"            # as the navigation calls it; its title is the guide's
            section = next((l.lstrip("#").strip() for l in reversed(lines[:line]) if re.match(r"#{2,6} ", l)), "")
            title = chapter + (f": {section}" if section else "")
            seen[title] = seen.get(title, 0) + 1
            if seen[title] > 1:
                title += f" ({seen[title]})"
            _examples.append({"id": f"{md.stem}-{line}", "title": title, "name": name, "program": program,
                              "scenario": scenario, "path": str(md.resolve()), "line": line})
    return _examples


def on_pre_build(**kwargs):
    global _examples
    _examples = None                # each build, `mkdocs serve`'s too, reads the guide's examples again


def on_page_markdown(markdown, page, config, **kwargs):
    here = str(pathlib.Path(page.file.abs_src_path).resolve())
    lines = markdown.split("\n")
    for ex in sorted((e for e in examples(config["docs_dir"]) if e["path"] == here), key=lambda e: -e["line"]):
        start = ex["line"] - 1
        opening = lines[start]
        indent = opening[: len(opening) - len(opening.lstrip())]
        fence = FENCE.match(opening).group(1)
        end = next(i for i in range(start + 1, len(lines)) if lines[i].strip() == fence)
        # HTML, since MkDocs would look for #example=… as a heading of the playground's page
        up = "../" * page.url.count("/")
        link = f'{indent}<p><a class="cl-try" href="{up}{PLAYGROUND}/#example={ex["id"]}">Try it in the playground</a></p>'
        lines[end + 1:end + 1] = ["", link]
    return "\n".join(lines)


def on_page_content(html, **kwargs):
    return TITLE.sub(lambda m: f'<span class="filename {MARKS[m.group(1)]}">{m.group(1)}', html)


def grammar_words(path):
    """{scope: [words]} of a TextMate grammar's patterns that are a plain list of words."""
    out = {}

    def walk(node):
        if isinstance(node, dict):
            m = WORDS.match(node.get("match", ""))
            if m and node.get("name"):
                out.setdefault(node["name"], []).extend(m.group(1).split("|"))
            for value in node.values():
                walk(value)
        elif isinstance(node, list):
            for value in node:
                walk(value)

    walk(json.loads(path.read_text(encoding="utf-8")))
    return out


def on_post_page(output, page, **kwargs):
    if page.file.src_uri == f"{SHELL}.md":
        output, changed = SEARCH_WORKER.subn(r'"search": "\1"', output)
        if changed != 1:
            raise PluginError(f"{SHELL}.md: the theme's search script isn't where the hook looks for it")
    return output


def add_shell(site, L):
    out = site / SHELL
    for worker in (site / "assets" / "javascripts" / "workers").glob("search.*.js"):
        shutil.copy(worker, out)
    shutil.copy(L.tfm / "shell" / "browser" / "device.js", out)
    if built := os.environ.get("CARDLANG_GUIDE_SHELL"):
        for name in SHELL_FILES:
            shutil.copy(pathlib.Path(built) / name, out)


def on_post_build(config, **kwargs):
    L = layout.at(ROOT)
    add_shell(pathlib.Path(config["site_dir"]), L)
    out = pathlib.Path(config["site_dir"]) / PLAYGROUND
    out.mkdir(parents=True, exist_ok=True)
    spec = importlib.util.spec_from_file_location("bundle", L.vscode / "bundle.py")
    bundle = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(bundle)
    with zipfile.ZipFile(out / "toolchain.zip", "w", zipfile.ZIP_DEFLATED) as z:
        for f in bundle.sources(L):
            z.write(f, f.relative_to(L.root).as_posix())
    shown = [{k: e[k] for k in ("id", "title", "name", "program", "scenario")} for e in examples(config["docs_dir"])]
    (out / "examples.json").write_text(json.dumps(shown, indent=1), encoding="utf-8")
    syntaxes = L.vscode / "syntaxes"
    words = {"cardlang": grammar_words(syntaxes / "cardlang.tmLanguage.json"),
             "scenario": grammar_words(syntaxes / "cardlang-scenario.tmLanguage.json")}
    (out / "language.json").write_text(json.dumps(words, indent=1), encoding="utf-8")
