"""The guide's playground in a real browser: Chromium, driven by Playwright, on the built site served locally.

It builds the site (mkdocs build --strict, into a temporary folder), serves it, and checks that the playground starts
Python, runs the first example with exactly the lines cardlang.playground gives under CPython, shows the image's
figures and the bytecode, reports a typed error as a diagnostic that moves the cursor, keeps an edit through a share
link, and that "Try it in the playground" opens its example, with no error in the browser's console. A refused request
to GitHub's API doesn't count: the site's theme asks it for the repository's figures, and it limits how often.

It needs the network (Pyodide from jsDelivr, CodeMirror from esm.sh), Playwright and its Chromium:
    uv sync --group browser
    uv run playwright install chromium
    uv run python -I tests/playground_browser_check.py .
It isn't one of run_checks' rows; the guide's workflow (.github/workflows/guide.yml) runs it.
"""
import os, sys, json, pathlib, tempfile, threading, functools, subprocess, http.server
from playwright.sync_api import sync_playwright
from cardlang import layout, playground

ROOT = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else layout.at().root
L = layout.at(ROOT)
START = 180_000                      # ms for Pyodide's first load, from the CDN
RUN = 60_000                         # ms for a run
GITHUB_API = "https://api.github.com/"

results = []
def check(name, cond, detail=""):
    results.append(bool(cond)); print(("PASS " if cond else "FAIL ") + name + ("" if cond else " | " + str(detail)[:400]))

class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args): pass

def serve(site):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(site)))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, f"http://127.0.0.1:{server.server_address[1]}/"

def console_error(message):
    """The text and address of an error in the browser's console, or None if it's no error or GitHub's API refusing."""
    if message.type != "error": return None
    url = message.location.get("url", "")
    if message.text.startswith("Failed to load resource") and url.startswith(GITHUB_API): return None
    return f"{message.text} at {url}"

def ready(page):
    page.wait_for_selector("#cl-pg-run:not([disabled])", timeout=START)

def run(page):
    page.click("#cl-pg-run")
    page.wait_for_function("document.getElementById('cl-pg-status').textContent.startsWith('Done')", timeout=RUN)

def main():
    site = pathlib.Path(tempfile.mkdtemp(prefix="playground-site-"))
    build = subprocess.run([sys.executable, "-m", "mkdocs", "build", "--strict", "-q", "-f", str(L.guide / "mkdocs.yml"),
                            "-d", str(site)], capture_output=True, text=True, env={**os.environ, "NO_MKDOCS_2_WARNING": "1"})
    check("the site builds", build.returncode == 0, build.stderr)
    if build.returncode: return False
    examples = json.loads((site / "playground" / "examples.json").read_text(encoding="utf-8"))
    server, base = serve(site)
    errors = []
    with sync_playwright() as p:
        browser = p.chromium.launch()
        context = browser.new_context()
        context.grant_permissions(["clipboard-read", "clipboard-write"], origin=base.rstrip("/"))
        page = context.new_page()
        page.on("console", lambda m: (e := console_error(m)) and errors.append(e))
        page.on("pageerror", lambda e: errors.append(str(e)))

        page.goto(base + "playground/")
        ready(page)
        check("the playground starts Python and the editor", page.inner_text("#cl-pg-status") == "Ready.",
              page.inner_text("#cl-pg-status"))
        check("the menu has every example of the guide", page.locator("#cl-pg-examples option").count() == len(examples) + 1)

        first = examples[0]
        want = playground.run(first["program"], first["scenario"])
        run(page)
        check("Run: the output is cardlang.playground's, line for line",
              page.inner_text("#cl-pg-output").strip() == "\n".join(want["steps"] + [want["result"]]),
              page.inner_text("#cl-pg-output"))
        page.click("[data-tab=image]")
        image = page.inner_text("#cl-pg-image")
        check("Image: the device image's size", page.is_visible("#cl-pg-image") and not page.is_visible("#cl-pg-output")
              and f"{want['figures']['image']} bytes" in image, image)
        page.click("[data-tab=bytecode]")
        check("Bytecode: the listing, with source lines",
              page.is_visible("#cl-pg-bytecode") and "; function 0" in page.inner_text("#cl-pg-bytecode")
              and "program.card:" in page.inner_text("#cl-pg-bytecode"))

        page.click("#cl-pg-program .cm-content")
        page.keyboard.press("Control+End")
        page.keyboard.type("\n$")
        page.keyboard.press("Control+Enter")
        page.wait_for_selector("a.cl-pg-diagnostic", timeout=RUN)
        diagnostic = page.inner_text("a.cl-pg-diagnostic")
        lines = first["program"].count("\n") + 2      # the program ends with a newline; "$" goes on a line after it
        check("a typed error: a diagnostic at its line, from Ctrl+Enter", diagnostic.startswith(f"program.card:{lines}:")
              and "CE-" in diagnostic, diagnostic)
        page.click("a.cl-pg-diagnostic")
        check("clicking the diagnostic moves the cursor to its line",
              page.inner_text("#cl-pg-program .cm-activeLine").strip() == "$", page.inner_text("#cl-pg-program .cm-activeLine"))

        page.click("#cl-pg-scenario .cm-content")
        page.keyboard.press("Control+End")
        page.keyboard.type("# kept by the link")
        page.click("#cl-pg-share")
        page.wait_for_function("location.hash.startsWith('#code=')", timeout=RUN)
        shared = page.url
        other = context.new_page()
        other.on("pageerror", lambda e: errors.append(str(e)))
        other.goto(shared)
        ready(other)
        scenario = other.inner_text("#cl-pg-scenario .cm-content")
        check("a share link keeps the edited program and scenario",
              "# kept by the link" in scenario and other.inner_text("#cl-pg-program .cm-content").rstrip().endswith("$")
              and other.input_value("#cl-pg-examples") == "", scenario[-200:])
        other.close()

        page.goto(base + "01-getting-started/")
        link = page.locator("a.cl-try").first
        href = link.get_attribute("href")
        link.click()
        page.wait_for_url("**/playground/#example=*", timeout=RUN)
        ready(page)
        wanted = href.split("#example=")[1]
        check("Try it in the playground opens its example", page.input_value("#cl-pg-examples") == wanted, href)
        run(page)
        check("... and it passes", page.inner_text("#cl-pg-output").strip().endswith("passed (pyvm)"),
              page.inner_text("#cl-pg-output")[-200:])
        browser.close()
    server.shutdown()
    check("no error in the browser's console", not errors, errors)
    print("ALL PASS" if all(results) else "FAILURES")
    return all(results)

if __name__ == "__main__":
    sys.exit(0 if main() else 1)
