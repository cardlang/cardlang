---
hide:
  - navigation
  - toc
---

# Playground

Write a CardLang program and a scenario, and run them here. The compiler checks the program, compiles it to the image a device would load, and runs the scenario on the Python VM, the same toolchain as `clc` ([chapter 9](09-testing-and-debugging.md)). **Run** or Ctrl+Enter runs it; **Image** shows the image's sizes, and **Bytecode** its code.

Everything runs in your browser, in [Pyodide](https://pyodide.org/), Python compiled to WebAssembly. Pyodide comes from the jsDelivr CDN, and the editor, [CodeMirror](https://codemirror.net/), from esm.sh; your code isn't sent anywhere. **Copy link** puts it in the link's `#`, which browsers don't send to the server.

<div class="cl-playground" id="cl-playground" markdown="0">
  <div class="cl-pg-bar">
    <select id="cl-pg-examples" aria-label="Examples"></select>
    <button id="cl-pg-run" class="md-button md-button--primary" disabled>Run</button>
    <button id="cl-pg-share" class="md-button">Copy link</button>
    <span id="cl-pg-status" role="status">Starting Python…</span>
  </div>
  <div class="cl-pg-editors">
    <div class="cl-pg-pane">
      <div class="cl-pg-label">program.card</div>
      <div id="cl-pg-program" class="cl-pg-editor"></div>
    </div>
    <div class="cl-pg-pane">
      <div class="cl-pg-label">program.scenario</div>
      <div id="cl-pg-scenario" class="cl-pg-editor"></div>
    </div>
  </div>
  <div class="cl-pg-tabs" role="tablist">
    <button role="tab" data-tab="output" aria-selected="true">Output</button>
    <button role="tab" data-tab="image" aria-selected="false">Image</button>
    <button role="tab" data-tab="bytecode" aria-selected="false">Bytecode</button>
  </div>
  <pre id="cl-pg-output" class="cl-pg-panel" data-panel="output"></pre>
  <pre id="cl-pg-image" class="cl-pg-panel" data-panel="image" hidden></pre>
  <pre id="cl-pg-bytecode" class="cl-pg-panel" data-panel="bytecode" hidden></pre>
</div>
