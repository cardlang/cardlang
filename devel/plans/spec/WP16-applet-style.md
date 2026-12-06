# WP16: the applets by the CardLang coding rules

**Status: done on 2026-12-06.** The rules, `language/style.md`, were agreed on 2026-12-05.

## 1. The goal

The three example applets (`examples/device-vault`, `fido2`, `piv`) follow `language/style.md`, and a check keeps them there. This is a clean-up: names, constants, comments, layout, and functions split where they are too long. Nothing an applet answers changes, and no format, command or error is redesigned. Where a redesign looks worth it, it is listed and the user is asked.

## 2. Where we are

2,153 lines in 20 files. Against the rules:

| | Count |
|---|---|
| Number literals outside constants, other than 0 and 1 | 589 |
| Lines over 100 columns | 191 |
| Locals of one or two letters, such as `n` and `at` | 72 |
| Results stored only to be dropped (`var n: u32 = attempt ...`) | 23 |
| Functions over 40 lines | 6, the longest 83 (`fido2/pin.card`) |

## 3. Decisions

| | Question | Decision |
|---|---|---|
| Q1 | Where the rules live | `language/style.md`, for this repository's applets (user) |
| Q2 | The line length | 100 columns (user) |
| Q3 | A formatter | None for now: a check reports the layout, and it's fixed by hand (user) |
| Q4 | Dropping a payload | A question for the language, a task of its own. Until then such a result is stored under a name that says what it is (user) |

## 4. How a change is proven

- **A change of names, constants, comments or layout** gives the same image, byte for byte, when built with `--no-debug`. Tried on FIDO2 on 2026-12-05: renaming a local, naming a constant and adding comments left the 7,478 bytes the same. A renamed persistent global may change the storage fingerprint (IMG-14), which the comparison then shows.
- **A change of structure** (a function split, functions in another order, a different expression) changes the image. It is proven by the applet's own check on all four backends, its scenarios, the full run, and, at the end, the TF-M checks, which run the three applets in the partition.

## 5. The steps

1. **The check.** `tests/card_style.py`, a row of the quick run, reads every applet with the compiler's front end and reports what section 9 of the rules lists. Files not converted yet are in a list, which can only get shorter. Two samples test the check itself. A small script compares two versions of an applet's `--no-debug` image.
2. **The pilot: the device vault.** The smallest of the three, and the newest. **The user judges the result** before the others are converted, and the rules are corrected if they turn out wrong.
3. **PIV.**
4. **FIDO2,** with the longest functions.
5. **The end:** the list is gone, `language/style.md` says the rules hold, the README figures of each applet (sizes, stack) are measured again, and the TF-M checks run.

Each applet is two commits: names, constants, comments and layout, proven by the same image; then the structure, proven by the tests. Each is committed when the user asks.

## 6. Not in this plan

- A formatter for CardLang.
- A short form for dropping a payload (Q4).
- The conformance corpus and `tests/testdata/`, which the rules don't cover.

## 7. Progress

**Step 1, 2026-12-05: done.**
- **`tests/card_style.py`** is a quick row of `run_checks`. It reads each file with the compiler's lexer, and its text for the comments and the layout, and checks AS-2, 3, 5 to 9, 11, 12, 14, 15, 18, 26 and 28 to 30. A comment `// AS-n: why` above a function excuses AS-n in it, and above a line, on that line. All 20 files are in its list. Against them it finds 534 numbers, 191 long lines, 88 short names, 10 functions with too many parameters or locals, 6 long functions and 3 nested too deep.
- **The samples:** `good.card` has no finding, with one exception excused; `bad.card` breaks each of the 16 rules the check knows. The comments of `bad.card` at first read as exceptions, `// AS-2: a body of…`, and excused what they described: they now say "Breaks AS-2".
- **`devel/measure/same_image.py`** compares each applet's `--no-debug` image at a commit and in the working tree. Writing `0x9A + 0` for a constant leaves the image the same, and `0x9A + 1` is found.
- **Left to the reader:** AS-1, 4, 10, 13, 16, 17 and 19 to 25, and most of AS-12, the spaces inside a line.

**Step 2, the device vault, 2026-12-05: done, for the user to judge.** Every file follows the rules with no exception.
- **The rename pass** gives the same image, byte for byte: the command bytes, the keys of every request and answer, the sizes of answers, the blob's offsets and the DER of the certificate request have names, and `at` and `n` became `written`, `offset` and names of what they hold. Long calls have one argument per line.
- **Found on the way:** the compiler folds arithmetic between constants in a declaration, but not in an expression. `input[PCR_LENGTH..PCR_LENGTH + DIGEST_LENGTH]` made the image 4 bytes longer, so the sum became a constant of its own. Folding it in the compiler would be a small optimisation.
- **The structure pass:**
  - `process` dispatches on the command's high four bits to five groups of two to five commands.
  - The certificate request is a file of its own, `csr.card`, in four functions.
  - `sign_der` signs a message and writes the signature in DER, for the request, attest and attested reads, which each did it themselves.
  - `verify_command`, `seal` and `unseal` each give a step to a function: the signature's check, the blob's header and its writing, and the header's check and the decryption.
  - The language has no reference locals, so `unseal` passes the blob's slice to each step.
- **What it costs:** code from 6,173 to 6,310 bytes (+2.2%), the image without debug information from 6,958 to 7,287 (+4.7%, 16 more functions in its table), and the stack from 588 to 685 bytes (+16%): the request is signed one frame deeper. The source went from 718 lines to 1,345: wrapped calls, named constants and a comment above each function.
- **The checks:** the vault's 139 checks on all four backends, its scenario, and the full run.

**Step 3, PIV, 2026-12-05: done.** Every file follows the rules, with one exception: `retries_left` maps 0 to 10 retries to their status words, and its numbers are the retries themselves (AS-18).
- **The rename pass** gives the same image: the parts of an APDU, the instructions, the BER-TLV tags of Parts 1 and 2, the objects' capacities, the PIN's layout and references, and the dynamic authentication template's bytes have names. The error set `Sw` is `StatusWord`. A `KeySpec` named as a constant made the image 2 bytes smaller, so it waited for the structure pass.
- **The structure pass:** `admin_authenticate` is a dispatch to the four steps of A.1 and A.2, with `admin_succeed` for what both protocols do at their end. `asymmetric_authenticate` hands ECDH and the signature to `agree` and `sign`. `pin_format` tests padding that comes too early first, so it nests two deep. The key specs are constants.
- **What it costs:** code from 4,104 to 4,176 bytes (+1.8%), the image without debug information from 4,655 to 4,815 (+3.4%), and the stack from 344 to 388 bytes (+13%). Persistent state is the same, 10,002 bytes.
- **The checks:** PIV's 69 checks on all four backends, and the full run.
- **For step 4:** chapter 10 of the guide walks through the FIDO2 applet, and may quote code that changes.

**Step 4, FIDO2, 2026-12-06: done.** Every file follows the rules with no exception.
- **The rename pass** gives the same image: the APDU's parts and NFC's instructions, the CTAP commands, the keys of every command's parameters and answers, the authenticator data's offsets and flags, the COSE identifiers and the PIN protocols' sizes have names. `n`, `at` and `p` became `result_length`, `written` and `positions`. `rk`, `up` and `uv`, CTAP's own names, joined the check's short names.
- **Found on the way:** a heredoc ate the backslash of a regular expression's `\1`, which put a control character where each renamed line's indentation was. The indentation was put back from the line above, and compared with the old file's line by line. Scripts with backslashes are files now, not heredocs. The comment rewrapping also merged the credential ID's formulas into a paragraph, and they were laid out again by hand.
- **The structure pass:**
  - `make_credential`, `get_assertion` and `client_pin`, of 110 to 139 lines, each became a short function and steps: reading and checking the request, drawing the credential, the flags, finding the credential, signing, writing the answer, and a function for each of clientPIN's subcommands. The order of their checks is the same, so they answer the same errors.
  - `ctap.card` and `pin.card` were over 400 lines. `make-credential.card`, `get-assertion.card`, `client-pin.card` and `pin-store.card` have the commands and the PIN itself.
  - The two loops that nested three and four deep give their inner checks to `offers_es256` and `own_credential`.
- **The guide:** chapter 10 quotes the applet in seven checked excerpts. They were rebuilt from the source for both commits, its map lists the new files, and the text names the functions the excerpt for getAssertion leaves out.
- **Two checks pointed at FIDO2's source:** the debug adapter's check set a breakpoint on line 30 of `ctap.card`, and now finds `get_info`'s first statement. The language server's check expects `client_pin` in `client-pin.card`.
- **What it costs:** code from 6,761 to 7,132 bytes (+5.5%), the image without debug information from 7,478 to 8,101 (+8.3%, 21 more functions in its table), and the stack from 842 to 937 bytes (+11%).
- **The checks:** FIDO2's 59 checks on all four backends, python-fido2's client against it on two, and the full run.

**Step 5, 2026-12-06: done.** The list of files not converted is gone from `card_style.py`, and `language/style.md` says that all of the applets follow the rules.
- **On TF-M,** both firmwares pass all of their checks with the converted applets: their scenarios in the partition, the suite with each applet's check, the build without test calls, and the restarts. The partition used at most 1,424 of its 8,192 bytes of stack, as before.
- **The figures of `vm/tfm/README.md`:** the three images take 20,203 bytes in the firmware, 1,112 more than before the plan (+5.8%), and debug information would add 42,747. The applets use 2,404 bytes of the arena, 236 more, from their deeper stacks.
- **What the plan cost, over the three applets:** code from 17,038 to 17,618 bytes (+3.4%), and the deepest stacks from 588, 842 and 344 bytes to 685, 937 and 388. The source went from 2,153 lines in 20 files to 3,720 in 25.
