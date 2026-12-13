// The playground (docs/playground.md): two editors, a Run button, and what clc would print, from
// cardlang.playground in a worker (playground-worker.js). CodeMirror comes from esm.sh, which gives all its packages
// one copy of @codemirror/state and view (jsDelivr's bundles load two, which CodeMirror refuses); its CardLang and
// scenario modes colour the words of the VS Code grammars, which guide/hooks.py writes to language.json.
// The page opens on #example=<id> (an example of examples.json), on #code=<program and scenario, compressed>
// (a shared link), or on the first example.

const ESM = "https://esm.sh/";
const SITE = new URL("../", import.meta.url);
const FILES = new URL("playground/", SITE);

let editors = null;
let worker = null;
let workerState = "starting";
const waiting = new Map();
let nextId = 1;

// ------------------------------------------------------------------ the worker
function startWorker() {
  if (worker) return;
  worker = new Worker(new URL("javascripts/playground-worker.js", SITE));
  worker.onmessage = (event) => {
    const m = event.data;
    if (m.ready) {
      workerState = "ready";
      status("Ready.");
      enableRun();
    } else if (m.failed) {
      workerState = "failed";
      status("Python didn't start: " + m.failed);
    } else if (waiting.has(m.id)) {
      waiting.get(m.id)(m);
      waiting.delete(m.id);
    }
  };
  worker.postMessage({ toolchain: new URL("toolchain.zip", FILES).href });
}

function ask(program, scenario) {
  const id = nextId++;
  return new Promise((resolve) => {
    waiting.set(id, resolve);
    worker.postMessage({ id, program, scenario });
  });
}

// ------------------------------------------------------------------ the editors
async function loadEditor() {
  const [{ EditorView, basicSetup }, language, { tags }, words] = await Promise.all([
    import(ESM + "codemirror@6.0.1"),
    import(ESM + "@codemirror/language@6.13.1"),
    import(ESM + "@lezer/highlight@1.2.5"),
    fetch(new URL("language.json", FILES)).then((r) => r.json()),
  ]);
  const { StreamLanguage, HighlightStyle, syntaxHighlighting } = language;

  const kinds = (grammar) => {
    const kind = new Map();
    for (const [scope, list] of Object.entries(grammar)) {
      const k = scope.startsWith("keyword") || scope.startsWith("storage") ? "keyword"
        : scope.startsWith("constant") ? "atom"
        : scope.startsWith("support.type") ? "type"
        : "builtin";
      for (const w of list) kind.set(w, k);
    }
    return kind;
  };
  const cardWords = kinds(words.cardlang);
  const scenarioWords = kinds(words.scenario);

  const cardlang = StreamLanguage.define({
    token(stream) {
      if (stream.eatSpace()) return null;
      if (stream.match("//")) { stream.skipToEnd(); return "comment"; }
      if (stream.match(/^b?"(?:[^"\\]|\\.)*"/)) return "string";
      if (stream.match(/^(?:0x[0-9A-Fa-f_]+|\d[\d_]*)/)) return "number";
      const word = stream.match(/^[A-Za-z_][A-Za-z0-9_]*/);
      if (word) return cardWords.get(word[0]) || (/^[A-Z]/.test(word[0]) ? "type" : "variable");
      if (stream.match(/^(?:[-+*/%&|^<>=!]=?|<<|>>|\.\.)/)) return "operator";
      stream.next();
      return null;
    },
  });
  const scenario = StreamLanguage.define({
    token(stream) {
      if (stream.eatSpace()) return null;
      if (stream.match("#")) { stream.skipToEnd(); return "comment"; }
      const word = stream.match(/^[A-Za-z_][A-Za-z0-9_]*/);
      if (word) return scenarioWords.get(word[0]) || (/^[0-9A-Fa-f]{2}$/.test(word[0]) ? "number" : null);
      if (stream.match(/^[0-9A-Fa-f]+/)) return "number";
      stream.next();
      return null;
    },
  });

  const colours = HighlightStyle.define([
    { tag: tags.keyword, color: "var(--md-code-hl-keyword-color)" },
    { tag: [tags.atom, tags.bool], color: "var(--md-code-hl-constant-color)" },
    { tag: tags.number, color: "var(--md-code-hl-number-color)" },
    { tag: tags.string, color: "var(--md-code-hl-string-color)" },
    { tag: tags.comment, color: "var(--md-code-hl-comment-color)" },
    { tag: tags.typeName, color: "var(--md-code-hl-name-color)" },
    { tag: tags.standard(tags.variableName), color: "var(--md-code-hl-function-color)" },
    { tag: tags.operator, color: "var(--md-code-hl-operator-color)" },
  ]);
  const theme = EditorView.theme({
    "&": { backgroundColor: "var(--md-code-bg-color)", color: "var(--md-code-fg-color)", height: "100%" },
    ".cm-scroller": { fontFamily: "var(--md-code-font-family)", fontSize: ".75rem" },
    ".cm-gutters": { backgroundColor: "var(--md-code-bg-color)", color: "var(--md-default-fg-color--lighter)", border: "none" },
    ".cm-activeLine, .cm-activeLineGutter": { backgroundColor: "var(--md-default-fg-color--lightest)" },
    "&.cm-focused .cm-cursor": { borderLeftColor: "var(--md-code-fg-color)" },
  });
  const make = (parent, mode) =>
    new EditorView({ parent, extensions: [basicSetup, mode, syntaxHighlighting(colours), theme] });
  return {
    program: make(document.getElementById("cl-pg-program"), cardlang),
    scenario: make(document.getElementById("cl-pg-scenario"), scenario),
  };
}

const text = (view) => view.state.doc.toString();
function setText(view, value) {
  view.dispatch({ changes: { from: 0, to: view.state.doc.length, insert: value } });
}

// ------------------------------------------------------------------ share links: #code=<deflated JSON, base64url>
async function pack(value) {
  const stream = new Blob([JSON.stringify(value)]).stream().pipeThrough(new CompressionStream("deflate-raw"));
  const bytes = new Uint8Array(await new Response(stream).arrayBuffer());
  return btoa(String.fromCharCode(...bytes)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

async function unpack(code) {
  const b64 = code.replace(/-/g, "+").replace(/_/g, "/");
  const bytes = Uint8Array.from(atob(b64), (c) => c.charCodeAt(0));
  const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream("deflate-raw"));
  return JSON.parse(await new Response(stream).text());
}

// ------------------------------------------------------------------ the page
function status(message) {
  const el = document.getElementById("cl-pg-status");
  if (el) el.textContent = message;
}

function enableRun() {
  const button = document.getElementById("cl-pg-run");
  if (button && editors) button.disabled = false;
}

function show(tab) {
  for (const b of document.querySelectorAll(".cl-pg-tabs [role=tab]")) b.setAttribute("aria-selected", b.dataset.tab === tab);
  for (const p of document.querySelectorAll(".cl-pg-panel")) p.hidden = p.dataset.panel !== tab;
}

function goToLine(line, column) {
  const doc = editors.program.state.doc;
  const at = doc.line(Math.min(Math.max(line, 1), doc.lines));
  editors.program.dispatch({ selection: { anchor: Math.min(at.from + Math.max(column - 1, 0), at.to) }, scrollIntoView: true });
  editors.program.focus();
}

function figures(f) {
  const rows = [
    ["binding", f.binding || "none named"],
    ["image", `${f.image} bytes, what a device loads (no debug information)`],
    ["code", `${f.code} bytes, in ${f.functions} function${f.functions === 1 ? "" : "s"}`],
    ["constants", `${f.constants} bytes`],
    ["stack", `${f.stack} bytes at most`],
    ["persistent", `${f.persistent} bytes`],
    ["session", `${f.session} bytes`],
    ["natives", `${f.natives} platform function${f.natives === 1 ? "" : "s"}`],
    ["debug", `${f.debug} bytes more in the Bytecode tab's image, for its source lines`],
  ];
  return rows.map(([k, v]) => k.padEnd(12) + v).join("\n");
}

function render(answer) {
  const output = document.getElementById("cl-pg-output");
  output.textContent = "";
  if (answer.error) {
    output.textContent = "The toolchain failed: " + answer.error;
    return;
  }
  const r = answer.result;
  if (r.diagnostics.length) {
    for (const d of r.diagnostics) {
      const line = document.createElement("a");
      line.href = "#";
      line.className = "cl-pg-diagnostic";
      line.textContent = `${d.file || "program.card"}:${d.line}:${d.column}: ${d.code}: ${d.message}\n`;
      line.addEventListener("click", (e) => { e.preventDefault(); goToLine(d.line, d.column); });
      output.append(line);
    }
    document.getElementById("cl-pg-image").textContent = "The program doesn't compile.";
    document.getElementById("cl-pg-bytecode").textContent = "The program doesn't compile.";
  } else {
    output.textContent = r.result ? [...r.steps, r.result].join("\n") : "Compiled. There's no scenario to run.";
    document.getElementById("cl-pg-image").textContent = figures(r.figures);
    document.getElementById("cl-pg-bytecode").textContent = r.disassembly;
  }
  show("output");
}

async function run() {
  if (workerState !== "ready" || !editors) return;
  const button = document.getElementById("cl-pg-run");
  button.disabled = true;
  status("Running…");
  const started = performance.now();
  const answer = await ask(text(editors.program), text(editors.scenario));
  render(answer);
  status(`Done in ${((performance.now() - started) / 1000).toFixed(2)} s.`);
  button.disabled = false;
}

async function open(examples) {
  const hash = location.hash.slice(1);
  const select = document.getElementById("cl-pg-examples");
  if (hash.startsWith("code=")) {
    try {
      const shared = await unpack(hash.slice(5));
      setText(editors.program, shared.program);
      setText(editors.scenario, shared.scenario);
      select.value = "";
      return;
    } catch (e) {
      status("The link's code couldn't be read: " + e);
    }
  }
  const wanted = hash.startsWith("example=") ? hash.slice(8) : null;
  const example = examples.find((e) => e.id === wanted) || examples[0];
  setText(editors.program, example.program);
  setText(editors.scenario, example.scenario);
  select.value = example.id;
}

async function init() {
  const root = document.getElementById("cl-playground");
  if (!root || root.dataset.ready) return;
  root.dataset.ready = "yes";
  startWorker();
  const examples = await fetch(new URL("examples.json", FILES)).then((r) => r.json());
  const select = document.getElementById("cl-pg-examples");
  select.append(new Option("Shared code", ""));
  select.options[0].hidden = true;
  for (const e of examples) select.append(new Option(e.title, e.id));
  select.addEventListener("change", () => {
    const e = examples.find((x) => x.id === select.value);
    if (!e) return;
    setText(editors.program, e.program);
    setText(editors.scenario, e.scenario);
    history.replaceState(null, "", "#example=" + e.id);
  });
  try {
    editors = await loadEditor();
  } catch (e) {
    status("The editor didn't load: " + e);
    return;
  }
  await open(examples);
  window.addEventListener("hashchange", () => {
    if (document.getElementById("cl-playground")) open(examples);
  });
  if (workerState === "ready") { status("Ready."); enableRun(); }
  document.getElementById("cl-pg-run").addEventListener("click", run);
  root.addEventListener("keydown", (e) => {
    if (e.key === "Enter" && (e.ctrlKey || e.metaKey)) { e.preventDefault(); run(); }
  }, true);
  document.getElementById("cl-pg-share").addEventListener("click", async () => {
    const code = await pack({ program: text(editors.program), scenario: text(editors.scenario) });
    history.replaceState(null, "", "#code=" + code);
    await navigator.clipboard.writeText(location.href).then(
      () => status("The link is copied."),
      () => status("The link is in the address bar."),
    );
  });
  for (const b of document.querySelectorAll(".cl-pg-tabs [role=tab]")) b.addEventListener("click", () => show(b.dataset.tab));
}

if (typeof document$ !== "undefined") document$.subscribe(init);   // Material's instant navigation
else init();
