// SPDX-License-Identifier: Apache-2.0 OR MIT
// Runs the shell's firmware on QEMU, in a page or in Node.js. The guide's page (guide/docs/javascripts/vault-shell.js) and
// save_state.mjs use it.

const TERMINAL_FD_INPUT = 1; // POLLIN
const TERMINAL_FD_OUTPUT = 4; // POLLOUT
const EAGAIN = 6;
const STDERR = 2;

// Starts the device. `qemu` is the address of qemu-system-arm.js, `image` the firmware as a Uint8Array, and `state` a
// state that save() gave, to go on from there. `output` gets what the device prints, as Uint8Arrays. `failed` gets a text
// if QEMU stops. With `monitor`, save() works. The result has type(text), which types on the device's serial port.
export async function startDevice({ qemu, image, state = null, output, failed = console.error, monitor = false }) {
  const typed = [];
  const errors = [];
  let files = null;
  let answers = ""; // what the monitor has said, while save() runs
  let saving = false;

  const show = (bytes) => {
    if (saving) answers += new TextDecoder().decode(bytes);
    else output(bytes);
  };
  const type = (text) => typed.push(...new TextEncoder().encode(text));

  const serial = monitor
    ? ["-chardev", "stdio,id=terminal,mux=on", "-serial", "chardev:terminal",
      "-object", "monitor-qmp,id=monitor,chardev=terminal"]
    : ["-monitor", "none", "-serial", "stdio"];
  const { default: start } = await import(qemu);
  start({
    arguments: ["-M", "mps2-an521", "-accel", "tcg,tb-size=32", "-display", "none", ...serial,
      "-device", "loader,file=/image.hex", ...(state ? ["-incoming", "file:/state"] : [])],
    preRun: [(qemuModule) => {
      files = qemuModule.FS;
      files.writeFile("/image.hex", image);
      if (state) files.writeFile("/state", state);
      // QEMU's standard input and output, which are the device's serial port. qemu-wait.patch asks poll().
      Object.assign(qemuModule.TTY.stream_ops, {
        read(stream, buffer, offset, length) {
          if (!typed.length) throw new files.ErrnoError(EAGAIN);
          const part = typed.splice(0, length);
          buffer.set(part, offset);
          return part.length;
        },
        write(stream, buffer, offset, length) {
          const bytes = Uint8Array.from(buffer.subarray(offset, offset + length));
          if (stream.fd === STDERR) errors.push(new TextDecoder().decode(bytes));
          else show(bytes);
          return length;
        },
        poll: () => TERMINAL_FD_OUTPUT | (typed.length ? TERMINAL_FD_INPUT : 0),
      });
    }],
    printErr: (line) => {
      if (!line.includes("unsupported syscall")) errors.push(line);
    },
    onAbort: (reason) => failed([...errors, `QEMU stopped: ${reason}`].join("\n")),
    onExit: (code) => failed([...errors, `QEMU ended with ${code}.`].join("\n")),
  }).catch((error) => failed([...errors, String(error)].join("\n")));

  // One command of QEMU's own protocol (QMP).
  async function ask(command) {
    answers = "";
    type(JSON.stringify(command) + "\n");
    while (!/"(return|error)"/.test(answers)) await new Promise((resolve) => setTimeout(resolve, 20));
    if (answers.includes('"error"')) throw new Error(answers);
    return answers;
  }

  // The state of the running device, for startDevice() later. The device can't be used after it.
  async function save() {
    saving = true;
    type("\x01c"); // from the serial port to the monitor
    await ask({ execute: "qmp_capabilities" });
    await ask({ execute: "migrate", arguments: { uri: "file:/saved" } });
    let status;
    do status = await ask({ execute: "query-migrate" });
    while (!/"status": "(completed|failed)"/.test(status));
    if (status.includes('"failed"')) throw new Error(status);
    return files.readFile("/saved");
  }

  return { type, save };
}
