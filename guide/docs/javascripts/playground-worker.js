// The playground's Python (docs/playground.md), in a worker so that the page stays responsive while it runs.
// It loads Pyodide, unpacks the toolchain bundle at /cardlang, laid out like the repository, and answers each
// {id, program, scenario} with {id, result}: cardlang.playground.run's answer, or {id, error}.

const PYODIDE = "https://cdn.jsdelivr.net/pyodide/v0.27.7/full/";
importScripts(PYODIDE + "pyodide.js");

let ready = null;

function start(toolchain) {
  ready = (async () => {
    const [py, zip] = await Promise.all([
      loadPyodide({ indexURL: PYODIDE }),
      fetch(toolchain).then((r) => {
        if (!r.ok) throw new Error(`${toolchain}: ${r.status}`);
        return r.arrayBuffer();
      }),
    ]);
    py.unpackArchive(zip, "zip", { extractDir: "/cardlang" });
    py.runPython(
      "import sys, json\nsys.path.insert(0, '/cardlang/src')\nfrom cardlang import playground\n" +
        "def answer(program, scenario):\n    return json.dumps(playground.run(program, scenario))\n" +
        "answer('', '')  # load the front end and its grammar now, not on the first run\n",
    );
    return py;
  })();
  ready.then(
    () => postMessage({ ready: true }),
    (e) => postMessage({ failed: String(e) }),
  );
}

onmessage = async (event) => {
  const message = event.data;
  if (message.toolchain) return start(message.toolchain);
  try {
    const py = await ready;
    const answer = py.globals.get("answer");
    const result = JSON.parse(answer(message.program, message.scenario));
    answer.destroy();
    postMessage({ id: message.id, result });
  } catch (e) {
    postMessage({ id: message.id, error: String(e) });
  }
};
