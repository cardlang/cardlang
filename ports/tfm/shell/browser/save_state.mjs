// Starts the shell's firmware on the WebAssembly QEMU, and saves the device's state at its first prompt (README.md).
//
//   node ports/tfm/shell/browser/save_state.mjs <folder with QEMU> <image.hex> <output folder>
//
// It writes state.gz, and start.txt with what the device printed until then, since a page that goes on from the state
// has missed it. It then starts a second device from the state, to see that it answers.
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { gzipSync } from "node:zlib";
import { startDevice } from "./device.js";

const [qemuFolder, imageFile, outputFolder] = process.argv.slice(2);
if (!outputFolder) {
  console.error("usage: node save_state.mjs <folder with QEMU> <image.hex> <output folder>");
  process.exit(2);
}
const LIMIT_MS = 180_000;
const MONITOR_LINE = /^\{"(QMP|timestamp)".*\r?\n/gm; // QEMU's monitor, on the same terminal
const qemu = pathToFileURL(resolve(qemuFolder, "qemu-system-arm.js")).href;
const image = new Uint8Array(readFileSync(imageFile));

setTimeout(() => {
  console.error("The device didn't answer in time.");
  process.exit(1);
}, LIMIT_MS);

// A device, and a function that waits until its output matches.
async function run(options) {
  let text = "";
  const device = await startDevice({
    qemu, image, ...options,
    output: (bytes) => (text += new TextDecoder().decode(bytes)),
    failed: (reason) => {
      console.error(reason);
      process.exit(1);
    },
  });
  const until = async (pattern) => {
    while (!pattern.test(text)) await new Promise((done) => setTimeout(done, 50));
    return text;
  };
  return { device, until };
}

const first = await run({ monitor: true });
const start = await first.until(/The Tab key lists the commands\.[^]*vault:~\$ /);
const state = await first.device.save();

const second = await run({ state });
second.device.type("vault info\r");
await second.until(/phase +provisioning[^]*vault:~\$ /);

mkdirSync(outputFolder, { recursive: true });
writeFileSync(join(outputFolder, "state.gz"), gzipSync(state, { level: 9 }));
writeFileSync(join(outputFolder, "start.txt"), start.replace(MONITOR_LINE, ""));
console.log(`saved the state, ${state.length} bytes, and a device that starts from it answers`);
process.exit(0);
