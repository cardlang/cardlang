"""The guide's page with the vault's shell (guide/docs/vault-shell.md) in a real browser, driven by Playwright.

It builds the site (mkdocs build --strict, into a temporary folder), serves it without the two headers that QEMU needs, as
GitHub Pages does, and then does what a reader would: it comes to the page through a link, starts the device, and presses
each block's button in turn. After each, the terminal must show what the text promises. A signature is verified with
`cryptography`. At the end it goes on to the playground, which must be a page without the headers, and start.

It needs the network (xterm.js and Pyodide from jsDelivr), Playwright with the browser, and the files that
ports/tfm/shell/browser/README.md builds, in the folder that CARDLANG_GUIDE_SHELL names:
    uv sync --group browser
    uv run --no-sync playwright install chromium
    uv run --no-sync python -I tests/vault_shell_browser_check.py . [--browser chromium|firefox|webkit]
It isn't one of run_checks' rows; the guide's workflow (.github/workflows/guide.yml) runs it in the three browsers.
"""
import argparse
import base64
import functools
import http.server
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import threading
import time

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from playwright.sync_api import Error, sync_playwright

from cardlang import layout

START_MS = 120_000                   # for the downloads and the first prompt
BLOCK_MS = 120_000                   # for the commands of one block, with a restart in some
PLAYGROUND_MS = 180_000              # for Pyodide's first load, from the CDN
SITE_URL = "https://cardlang.github.io/cardlang/"
FIREFOX_ABORTED = "status=2152398850"             # NS_BINDING_ABORTED: a font that was still loading when the page was left
GITHUB_API = "https://api.github.com/"   # the theme asks it for the repository's figures, and it limits how often

# What the terminal must show after each block, by the block's first command.
EXPECTED = {
    "vault info": [r"phase +provisioning", "BEGIN PUBLIC KEY"],
    "vault backend_key": ["The vault is locked"],
    "vault sign hello": [r"signature  \S+", "openssl dgst"],
    'vault seal wifi "my password"': [r"^010000000000[0-9a-f]+", r"^my password$"],
    "attack flip wifi 40": ["The vault refused: BadBlob"],
    "vault counter inc 0": ["counter 0 is at 1", r"^010000000001[0-9a-f]+", r"^new password$"],
    "vault unseal wifi": ["The vault refused: RolledBack", "byte 5 was 00, and is now 01", "The vault refused: BadBlob"],
    'backend send "start the pump"': ["The vault accepted it", "The vault refused: Replayed"],
    "journal cut": ["counter 1 is at 0", "NOT A VALID RECORD"],
}

TEXT = """() => {
  const buffer = document.getElementById("cl-shell-terminal").terminal.buffer.active;
  let text = "";
  for (let i = 0; i < buffer.length; i++) {
    const line = buffer.getLine(i);
    text += (line.isWrapped ? "" : "\\n") + line.translateToString(true);
  }
  return text;
}"""

results = []


def check(name, ok, detail=""):
    results.append(bool(ok))
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else " | " + str(detail)[:1500]), flush=True)


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def serve(site):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(site)))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, f"http://127.0.0.1:{server.server_address[1]}/"


def build(guide):
    site = pathlib.Path(tempfile.mkdtemp(prefix="vault-shell-site-"))
    done = subprocess.run([sys.executable, "-m", "mkdocs", "build", "--strict", "-q", "-f", str(guide / "mkdocs.yml"),
                           "-d", str(site)], capture_output=True, text=True, env={**os.environ, "NO_MKDOCS_2_WARNING": "1"})
    check("the site builds", done.returncode == 0, done.stderr)
    return site if done.returncode == 0 else None


def check_signature(text):
    key = re.search(r"-----BEGIN PUBLIC KEY-----.*?-----END PUBLIC KEY-----", text, re.DOTALL)
    signature = re.search(r"^signature  (\S+)", text, re.MULTILINE)
    try:
        serialization.load_pem_public_key(key[0].encode()).verify(base64.b64decode(signature[1]), b"hello",
                                                                  ec.ECDSA(hashes.SHA256()))
        check("the signature is the device's", True)
    except (InvalidSignature, TypeError, ValueError) as e:
        check("the signature is the device's", False, f"{e!r} in {text}")


def try_page(page, base):
    with page.expect_response("**/sitemap.xml"):
        page.goto(base)
    page.wait_for_timeout(500)                       # until the theme has read the site map
    page.evaluate("window.sameDocument = true")
    page.click("a[href$='vault-shell/']")
    page.wait_for_selector("#cl-shell-start")
    check("the theme's instant navigation goes to the page", page.evaluate("window.sameDocument === true"))
    began = time.monotonic()
    page.click("#cl-shell-start")
    page.wait_for_selector(".cl-shell-type:not([disabled])", timeout=START_MS)
    check(f"the device starts, in {time.monotonic() - began:.1f} s", "Running" in page.inner_text("#cl-shell-status"))
    text = page.evaluate(TEXT)
    check("the terminal shows how the device started", "Booting Zephyr" in text, text)
    check("and nothing of QEMU's own", not re.search("QMP|qemu|save_state", text), text)

    seen = page.evaluate(TEXT).rstrip()
    for block in page.locator(".cl-commands").all():
        command = block.locator("code").inner_text().split("\n")[0]
        began = time.monotonic()
        block.locator(".cl-shell-type").click()
        page.wait_for_function("document.querySelector('.cl-shell-type').disabled")
        page.wait_for_selector(".cl-shell-type:not([disabled])", timeout=BLOCK_MS)
        text = page.evaluate(TEXT).rstrip()
        answer = text[len(seen):]
        seen = text
        missing = [w for w in EXPECTED.pop(command, ["a block that this test knows"]) if not re.search(w, answer, re.MULTILINE)]
        check(f"{command}, in {time.monotonic() - began:.1f} s", not missing, f"no {missing} in {answer}")
    check("every expected block is on the page", not EXPECTED, list(EXPECTED))
    check("the page shows no HTML tags", "</div>" not in page.inner_text("article"))
    check_signature(seen)

    page.click("#cl-shell-terminal")
    page.keyboard.type("vault counter read 7")
    page.keyboard.press("Enter")
    try:
        page.wait_for_function(f"({TEXT})().includes('counter 7 is at 0')", timeout=BLOCK_MS)
        check("typing in the terminal", True)
    except Error:
        check("typing in the terminal", False, page.evaluate(TEXT)[-500:])

    with page.expect_navigation():
        page.click("#cl-shell-again")
    page.wait_for_selector(".cl-shell-type:not([disabled])", timeout=START_MS)
    check("New device starts again", "counter 7" not in page.evaluate(TEXT), page.evaluate(TEXT))


def try_search(page):
    page.click(".md-search__input")
    page.keyboard.type("outcome")                    # the theme looks at the text when a key is released
    try:
        page.wait_for_selector(".md-search-result__item", state="attached", timeout=30_000)
        check("the guide's search works on the page", True)
    except Error as e:
        check("the guide's search works on the page", False, e)
    page.keyboard.press("Escape")


def try_playground(page):
    page.evaluate("document.querySelector(\"a[href$='playground/']\").click()")
    page.wait_for_url("**/playground/")
    check("the playground is a page without the headers", not page.evaluate("crossOriginIsolated"))
    page.wait_for_selector("#cl-pg-run:not([disabled])", timeout=PLAYGROUND_MS)
    check("the playground starts", page.inner_text("#cl-pg-status") == "Ready.", page.inner_text("#cl-pg-status"))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("root", nargs="?", type=pathlib.Path)
    ap.add_argument("--browser", choices=["chromium", "firefox", "webkit"], default="chromium")
    args = ap.parse_args()
    if not os.environ.get("CARDLANG_GUIDE_SHELL"):
        sys.exit("CARDLANG_GUIDE_SHELL must name the folder that ports/tfm/shell/browser/README.md builds")

    site = build(layout.at(args.root.resolve() if args.root else None).guide)
    if site is None:
        return 1
    server, base = serve(site)
    # The theme only navigates without loading a new document to pages that the site map has, under this address.
    sitemap = site / "sitemap.xml"
    sitemap.write_text(sitemap.read_text(encoding="utf-8").replace(SITE_URL, base), encoding="utf-8")
    errors = []
    with sync_playwright() as p:
        browser = getattr(p, args.browser).launch()
        page = browser.new_page(viewport={"width": 1440, "height": 900})
        page.on("console", lambda m: errors.append(f"{m.text} at {m.location.get('url')}") if m.type == "error" and
                not m.location.get("url", "").startswith(GITHUB_API) and FIREFOX_ABORTED not in m.text else None)
        page.on("pageerror", lambda e: errors.append(str(e)))
        try:
            try_page(page, base)
            try_search(page)
            try_playground(page)
        except Error as e:
            check("the page goes on", False, f"{e}\n{errors}")
        browser.close()
    server.shutdown()
    check("no error in the browser's console", not errors, errors)
    print("ALL PASS" if all(results) else "FAILURES")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
