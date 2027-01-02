# The execution harness

One scenario runner for every CardLang execution backend (`vm/decisions.md` V-10). There are five backends, which run the same tests:

| Backend | What it runs |
|---|---|
| `interp` | The reference interpreter |
| `pyvm` | The compiler and the Python VM |
| `cvm` | The C VM, through cffi (`cvm_backend.py`). It's the CMake build in `ports/host/build`, or in the folder that `CARDLANG_CVM_BUILD` names |
| `cvmj` | The same C VM, with its partitions and keys in the storage journal on a simulated flash (`ports/host/README.md`). Every session starts with a recovery from the flash, as after a restart, and an interrupted commit is a power cut in the flash simulator |
| `tfm` | The C VM in a secure partition of TF-M, on QEMU (`ports/tfm/README.md`). Each card starts its own QEMU and loads the program's image into the partition's RAM. It needs `qemu-system-arm`, or the program that `CARDLANG_QEMU` names, and the firmware, in `ports/tfm/upstream/build` or the folder that `CARDLANG_TFM_BUILD` names |

- `scenario.py`: the scenario runner, the binding encoders (`status_word`, `raw_envelope`), and the command line.
- `backends.py`: the backend table and `build(name, files, binding=None)`.
- `tfm_bridge.py`: the host side of the bridge to the TF-M partition on QEMU (`ports/tfm/README.md`), and a card, with the interface below, for an applet built into the firmware. Standard library only.

```bash
uv run python -I -m cardlang.harness.scenario . --backend interp
```

```bash
uv run python -I examples/fido2/check.py . --backend pyvm
```

## The backend interface

`backends.build` checks the program with the reference checkers and builds a *card*. A program that does not compile raises `BuildError`. The card offers one method per scenario step:

| Method | Scenario step | Meaning |
|---|---|---|
| `install()` | `install` | Persistent state gets its defaults; `on_install` runs. Returns its outcome; on `Err` or a trap the application is not installed (BP-55) |
| `session_start()` | `session_start`, `power_on` | A session start (STA-4, profile BP-56); `on_session_start` runs. Returns its outcome; on `Err` or a trap the application is unavailable until the next session start (BP-55) |
| `session_end()` | `session_end` | A session end: session state, volatile keys and session operations are discarded |
| `reset()` | `reset` | A security reset (RTF-9) |
| `restart()` | `restart` | The device loses power and starts again (RTF-10): all RAM is gone, and an installed application is still installed, with no session. `pyvm`, `cvm` and `cvmj` load the image into a new VM context over the same storage and resume it (VEX-43), and `cvmj` also recovers the journal from the flash. `tfm` resets QEMU, loads the image again onto the storage as it is, and gives the test generator a new seed. It does the same after a fatal failure, such as an interrupted commit, because the partition then restarts the device by itself |
| `select()` | `select` | ISO 7816 SELECT: runs `on_select`, if declared, and returns its outcome (BP-50a). After a `deselect`, it first starts a new session (BP-56) |
| `deselect()` | `deselect` | ISO 7816: another application is selected, which ends the session (BP-55, BP-56) |
| `seed(data)` | `seed <hex>` | Test hook: seeds the deterministic random generator |
| `interrupt_next_commit(n=1)` | `interrupt during-commit [n]` | Test hook: the n-th commit from now is interrupted by a power loss. A commit is a transaction's end, or a write to persistent state or a persistent key change outside a transaction |
| `command(request, capacity)` | `command <hex> [capacity n]` | Runs the command handler; returns its outcome |

`install()`, `session_start()`, `select()` and `command()` return an *outcome*; a handler that is not declared gives `("ok", [])`:

| Outcome | Meaning |
|---|---|
| `("ok", [bytes])` | `Ok(count)`, with the first `count` bytes of the response |
| `("err", "app", code)` | An application error, with its code |
| `("err", "platform", "Member")` | A `CardError`, by member name |
| `("trap", "KIND")` | A trap, by its RTF-4 kind |
| `("trap", None)` | A command to an application that is unavailable (BP-55). A scenario checks it with a bare `expect trap` |
| `("none",)` | No response: a power loss or a security reset |

The runner turns outcomes into status words or raw envelopes for the `expect sw` and `expect raw` forms, and a success into its length for `expect ok length n`. Backends never encode bindings themselves.
