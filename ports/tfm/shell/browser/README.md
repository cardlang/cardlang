# The shell in a browser

The guide's page [Attack a device vault](../../../../guide/docs/vault-shell.md) runs the shell of the folder above in the reader's browser, on QEMU built for WebAssembly. This folder builds what the page needs. The site's build copies the result next to the page (`guide/hooks.py`), and the workflow `.github/workflows/guide.yml` does all of it on GitHub.

- `build_qemu.sh` builds QEMU 11.2.0 with Emscripten and only the MPS2 boards. It's based on QEMU's own recipe for WebAssembly.
- `qemu-wait.patch` changes how QEMU waits for input. Without it, nothing that is typed reaches the device.
- `qemu_devices.mak` lists the devices that are compiled.
- `device.js` starts the firmware, in a page or in Node.js, and connects its serial port.
- `save_state.mjs` starts the firmware once and saves the device's state at the first prompt. The page goes on from there, so the reader waits about a second instead of 5 to 20.

## Building it

On Linux, with the tools that `build_qemu.sh` names at its top. The script downloads 540 MB and needs about 4 GB in its work folder. From the repository root, with `<build folder>` the shell's ([how to build it](../README.md#building)):

```bash
ports/tfm/shell/browser/build_qemu.sh <work folder> <page folder>
cp <build folder>/zephyr/tfm_merged.hex <page folder>/vault-shell.hex
node ports/tfm/shell/browser/save_state.mjs <page folder> <page folder>/vault-shell.hex <page folder>
```

A saved state belongs to one build of QEMU and one of the firmware, so save it again when either changes. Then look at the site with:

```bash
CARDLANG_GUIDE_SHELL=<page folder> uv run mkdocs serve -f guide/mkdocs.yml
```

The test is `tests/vault_shell_browser_check.py`, which opens the built page in a browser and goes through its commands.

## How the page gets its threads

QEMU runs in several threads with shared memory. Browsers only allow that on a page that is sent with two HTTP headers, COOP and COEP, which GitHub Pages can't send. The page has a small service worker that adds them (`guide/docs/vault-shell/sw.js`). It's responsible for this one page only, so the playground and the rest of the guide aren't affected.

## Licences

QEMU is under the GNU GPL, version 2, and the changes in `qemu-wait.patch` are under the licences of the files they change. Whoever publishes the built files has to offer their source as well: the archives and the revision that `build_qemu.sh` names, the patch, and the scripts here. The libraries built into QEMU have licences of their own: GLib (LGPL 2.1 or later), PCRE2 (BSD), libffi and Pixman (MIT), zlib, and libfdt (GPL 2 or BSD).
