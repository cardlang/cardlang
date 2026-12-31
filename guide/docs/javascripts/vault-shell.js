// SPDX-License-Identifier: Apache-2.0 OR MIT
// The page of the vault's shell (docs/vault-shell.md): a terminal on a device that QEMU emulates in the browser, and a
// button on each of the page's command blocks, which types them. guide/hooks.py puts the files of QEMU, the firmware and
// the saved state next to the page, and device.js, which starts them (ports/tfm/shell/browser/). The terminal, xterm.js,
// comes from jsDelivr.
//
// QEMU needs a page with two headers, which the service worker vault-shell/sw.js adds. So the first Start registers it
// and loads the page again. Such a page also restricts what other pages may load, so a link out of it loads its target
// anew, without Material's instant navigation.

const XTERM = "https://cdn.jsdelivr.net/npm/@xterm/xterm@6.0.0/";
const SITE = new URL("../", import.meta.url);
const FILES = new URL("vault-shell/", SITE);
const STARTING = "cl-shell-starting"; // in sessionStorage while the page loads again
const PROMPT = "vault:~$ ";
const QUESTION = "Type yes to lock the vault: ";
const COLUMNS = 104; // the longest line that the device prints when it starts
const LINE_HEIGHT = 14; // of the terminal's font, in pixels
const PADDING = 16; // above and below the lines
const TERMINAL_CODES = /\x1b(\[[0-9;?]*[A-Za-z]|[78])/g;

let device = null;
let terminal = null;
let printed = ""; // the device's latest output
let watchers = [];
let busy = false;

class MissingFile extends Error {}

const element = (id) => document.getElementById(id);
const status = (text) => (element("cl-shell-status").textContent = text);

function fail(reason) {
  console.error(reason);
  status(reason instanceof MissingFile ? "This copy of the guide was built without the device." :
    "The device can't run in this browser. You can still run it on your computer, as described at the end of the page.");
  setButtons(false);
}

function setButtons(enabled) {
  for (const button of document.querySelectorAll(".cl-shell-type")) button.disabled = !enabled;
}

// ------------------------------------------------------------------ the device
function print(bytes) {
  terminal.write(bytes);
  printed = (printed + new TextDecoder().decode(bytes)).slice(-4000);
  const text = printed.replace(TERMINAL_CODES, "");
  if (text.endsWith(PROMPT) || text.endsWith(QUESTION)) {
    const ready = watchers;
    watchers = [];
    for (const done of ready) done();
  }
}

// Types a line, and waits until the device asks for the next one.
function typeLine(line) {
  const answered = new Promise((resolve) => watchers.push(resolve));
  printed = "";
  device.type(line + "\r");
  return answered;
}

async function typeLines(lines) {
  if (!device || busy) return;
  busy = true;
  setButtons(false);
  for (const line of lines) await typeLine(line);
  busy = false;
  setButtons(true);
  terminal.focus();
}

async function file(name) {
  const response = await fetch(new URL(name, FILES));
  if (response.status === 404) throw new MissingFile(name);
  if (!response.ok) throw new Error(`${name}: ${response.status}`);
  return response;
}

async function start() {
  element("cl-shell-start").disabled = true;
  if (!window.crossOriginIsolated) {
    status("Preparing the page…");
    await activated(await navigator.serviceWorker.register(new URL("sw.js", FILES)));
    sessionStorage.setItem(STARTING, "yes");
    location.reload();
    return;
  }

  status("Downloading the device, about 6 MB…");
  const [{ Terminal }, { startDevice }, image, state, text] = await Promise.all([
    import(XTERM + "lib/xterm.mjs"),
    import(new URL("device.js", FILES)),
    file("vault-shell.hex").then((r) => r.arrayBuffer()),
    file("state.gz").then((r) => new Response(r.body.pipeThrough(new DecompressionStream("gzip"))).arrayBuffer()),
    file("start.txt").then((r) => r.text()),
    style(XTERM + "css/xterm.css"),
  ]);
  const screen = element("cl-shell-terminal");
  screen.replaceChildren();
  const rows = Math.max(8, Math.floor((screen.clientHeight - PADDING) / LINE_HEIGHT));
  terminal = new Terminal({ cols: COLUMNS, rows, fontSize: 12, scrollback: 5000,
    theme: { background: "#0B1724", foreground: "#E8F1F7", cursor: "#27CBA5" } });
  terminal.open(screen);
  screen.terminal = terminal; // for tests/vault_shell_browser_check.py
  // The saved state was taken at the first prompt, so what the device printed before that comes from a file.
  terminal.write(text.slice(0, text.lastIndexOf("\n") + 1));

  device = await startDevice({
    qemu: new URL("qemu-system-arm.js", FILES).href,
    image: new Uint8Array(image), state: new Uint8Array(state), output: print, failed: fail,
  });
  terminal.onData((typed) => device.type(typed));
  await typeLine("");
  status("Running. Type here, or use the buttons in the text.");
  element("cl-shell-again").hidden = false;
  element("cl-shell-start").hidden = true;
  setButtons(true);
  terminal.focus();
}

// Waits for the service worker of a registration. navigator.serviceWorker.ready would wait for ever if the reader came
// through a link in the guide: the document is then still the one of the first page, which has no service worker.
function activated(registration) {
  const worker = registration.active ?? registration.waiting ?? registration.installing;
  return new Promise((resolve, reject) => {
    const look = () => {
      if (worker.state === "activated") resolve();
      if (worker.state === "redundant") reject(new Error("The service worker didn't start."));
    };
    worker.addEventListener("statechange", look);
    look();
  });
}

function style(address) {
  return new Promise((resolve, reject) => {
    const link = Object.assign(document.createElement("link"), {
      rel: "stylesheet", href: address, crossOrigin: "anonymous", onload: resolve, onerror: reject });
    document.head.append(link);
  });
}

// ------------------------------------------------------------------ the page
// A link out of a page that runs, or has run, the device loads its target anew.
function leaveCompletely(event) {
  const link = event.target.closest?.("a[href]");
  if (!link || event.defaultPrevented || event.ctrlKey || event.metaKey || event.shiftKey || link.target) return;
  const target = new URL(link.href);
  if (target.origin !== location.origin || target.pathname === location.pathname) return;
  event.preventDefault();
  event.stopImmediatePropagation();
  location.href = target.href;
}

function init() {
  const root = element("cl-shell");
  if (!root || root.dataset.ready) return;
  root.dataset.ready = "yes";
  for (const block of document.querySelectorAll(".cl-commands")) {
    const lines = block.querySelector("code").textContent.trim().split("\n");
    const button = Object.assign(document.createElement("button"), {
      type: "button", className: "cl-shell-type", textContent: "Type it", disabled: true });
    button.addEventListener("click", () => typeLines(lines));
    block.append(button);
  }
  const again = () => {
    sessionStorage.setItem(STARTING, "yes");
    location.reload();
  };
  element("cl-shell-again").addEventListener("click", again);
  element("cl-shell-start").addEventListener("click", () => start().catch(fail));

  const starting = sessionStorage.getItem(STARTING);
  sessionStorage.removeItem(STARTING);
  if (window.crossOriginIsolated) document.addEventListener("click", leaveCompletely, true);
  if (!starting) return;
  if (window.crossOriginIsolated) start().catch(fail);
  else fail("The page didn't get its headers.");
}

if (typeof document$ !== "undefined") document$.subscribe(init); // Material's instant navigation
else init();
