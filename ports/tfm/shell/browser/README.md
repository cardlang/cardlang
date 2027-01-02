# The shell in a browser

The guide's page [CardLang on TF-M](../../../../guide/docs/vault-shell.md) lets readers use the shell of the folder above without installing anything. The browser runs QEMU, compiled to WebAssembly, and QEMU runs the shell's firmware. This folder builds what the page needs for that: QEMU, the firmware, a saved state of the device, and the licences.

GitHub does all of it for the published site, in the workflow `.github/workflows/guide.yml`. You only need to do it yourself to try a change to the page or to the shell in it.

## The files

- `build_qemu.sh` builds QEMU 11.2.0 with Emscripten and only the MPS2 boards. It's based on QEMU's own recipe for WebAssembly.
- `qemu-wait.patch` changes how QEMU waits for input. Without it, nothing that is typed reaches the device.
- `qemu_devices.mak` lists the devices that are compiled.
- `device.js` starts the firmware, in a page or in Node.js, and connects its serial port.
- `firmware_licences.sh` collects the licences of what the firmware contains.
- `save_state.mjs` starts the firmware once and saves the device's state at the first prompt. The page goes on from there, so the reader waits about a second instead of 5 to 20.
- `LICENSE-MIT` is for `device.js` and one script of the page ([below](#licences)).

## Building it

On Linux, with the tools that `build_qemu.sh` names at its top. The script downloads 540 MB and needs about 4 GB in its work folder. From the repository root, with `<build folder>` the shell's ([how to build it](../README.md#building)):

```bash
ports/tfm/shell/browser/build_qemu.sh <work folder> <page folder>
cp <build folder>/zephyr/tfm_merged.hex <page folder>/vault-shell.hex
ports/tfm/shell/browser/firmware_licences.sh <page folder>
node ports/tfm/shell/browser/save_state.mjs <page folder> <page folder>/vault-shell.hex <page folder>
```

A saved state belongs to one build of QEMU and one of the firmware, so save it again when either changes. The site's build copies the page folder next to the page (`guide/hooks.py`), if you name it:

```bash
CARDLANG_GUIDE_SHELL=<page folder> uv run mkdocs serve -f guide/mkdocs.yml
```

The test is `tests/vault_shell_browser_check.py`, which opens the built page in a browser and goes through its commands.

## How the page gets its threads

QEMU runs in several threads with shared memory. Browsers only allow that on a page that is sent with two HTTP headers, COOP and COEP, which GitHub Pages can't send. The page has a small service worker that adds them (`guide/docs/vault-shell/sw.js`). It's responsible for this one page only, so the playground and the rest of the guide aren't affected.

## Licences

QEMU is under the GNU GPL, version 2, and the changes in `qemu-wait.patch` are under the licences of the files they change. The site offers the licence texts next to the files, in `licences-qemu.txt` and `licences-firmware.txt`.

Whoever publishes a build of QEMU has to offer its source as well. Ours is in the release [`qemu-wasm-11.2.0-1`](https://github.com/cardlang/cardlang/releases/tag/qemu-wasm-11.2.0-1): the archives that `build_qemu.sh` puts in `<work folder>/sources`, and this folder. When `build_qemu.sh`, the patch or the device list changes, make a new release before the change reaches `main`, since that publishes the site. Then change the release's name here and on the page.

`device.js` and the page's `vault-shell.js` run in one page with QEMU. You can use these two under the [MIT licence](LICENSE-MIT) instead of the repository's Apache License 2.0, which isn't compatible with GPL version 2.
