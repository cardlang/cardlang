# The pull request to Token2

Sent on 2026-12-24 as [pull request 18](https://github.com/token2/token2-fido-bridge/pull/18), from the `cardlang` account's fork, branch `keepalive`, commit `ad6553a`.

To `token2/token2-fido-bridge`, branch `main` (written on `aa7bebc`). The change is in `keepalive.patch`. Commit message: `Send CTAPHID keepalives while the card works`.

**Title:** Send CTAPHID keepalives while the card works

**Text:**

---

For #17.

### Why

`handle_cbor()` waits in `dev->call()` until the card has answered, and the host hears nothing in the meantime. Browsers take that silence for a dead key. With a card that pauses during makeCredential, I measured:

| Browser | Still registers after | Gives up after |
|---|---|---|
| Firefox 162 | 1 s | 2 s |
| Chromium 159 | 15 s | 20 s |

### What

- `handle_cbor()` runs the card's command on a second thread. Meanwhile, the main thread sends `CTAPHID_KEEPALIVE` with status 1 (processing) every 100 ms. A card that answers in less than that gets no keepalives, so nothing changes for it.
- This covers both kinds of card: those that answer `91 00` and are polled, and those that hold the APDU until they're done.
- Errors from the card's thread reach the same handlers as before.
- `CMakeLists.txt` links `Threads::Threads`, which systems with a glibc older than 2.34 need.

### Not in this change

- The status byte a card returns with `91 00` still isn't passed on: the host always gets "processing".
- `CTAPHID_CANCEL` still isn't handled while the card works, as before.
- `CTAPHID_MSG` (U2F) gets no keepalives.

### How I tested

On Ubuntu 24.04, with a software FIDO2 card behind vsmartcard's virtual reader. **I haven't tried it with a physical card.**

- Builds without warnings (`-Wall -Wextra`).
- With a 25-second pause in makeCredential, Firefox 162 (headless) and Chromium 159 both register. Without the change, both fail.
- Without a pause, Firefox registers as before.
- When the card is removed during the command, the browser gets an error at once, the virtual device goes away, and the next card works.
- An error status from the card still reaches the browser.

I left `debian/changelog` alone.
