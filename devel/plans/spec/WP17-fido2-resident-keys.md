# WP17: FIDO2 resident keys and credProtect

**Status: planned on 2026-12-11.** Asked for by the user after the first runs of FIDO's conformance tools (1.9.3.5, *CTAP2.0 Authenticator Tests*) against `examples/fido2`: 102 of 105 passed once the request parsing was strict. Packed self-attestation, one of the three failures, is done (step 0 below). The other real failure is credProtect, which those tools require of every CTAP 2.0 authenticator, and whose tests make *discoverable* (resident) credentials, which the applet doesn't support: it keeps nothing per credential.

## 1. The goal

The FIDO2 example:
- **keeps discoverable credentials** on the authenticator, in a fixed number of slots: `rk: true` in makeCredential, getAssertion without an `allowList`, `authenticatorGetNextAssertion` (0x08), and getInfo saying `rk: true`;
- **supports the credProtect extension** (CTAP 2.1 §12.1), levels 1 to 3, for discoverable and non-resident credentials alike, and lists it in getInfo;
- **passes FIDO's conformance tools** except what they need that this plan leaves out (section 7), with `metadata-statement.json` describing the authenticator as it is.

It stays CTAP 2.0 (`FIDO_2_0`) over NFC, with the PIN as its only user verification.

## 2. Where we are

- **Credentials are stateless.** A credential ID is a 32-byte nonce and a 16-byte tag, a MAC over the RP ID's hash and the nonce; its private key is derived from the nonce (`credentials.card`). Nothing is stored per credential, and authenticatorReset only changes the keys those derivations use.
- **State:** the signature counter, the PIN and its counters are persistent; the PIN failures and the PIN token are session state.
- **authData has a fixed length** (`AUTH_LENGTH`, 180 bytes), with no extensions.
- **Packed self-attestation** (step 0, on branch `fido2-conformance`): makeCredential's answer is `{1: "packed", 2: authData, 3: {"alg": -7, "sig": …}}`, signed by the new credential's own key; the metadata says `basic_surrogate`.

## 3. Questions

The user took every recommendation on 2026-12-11.

| | Question | Recommendation |
|---|---|---|
| Q1 | How many slots for discoverable credentials | **16.** About 280 bytes each, so 4.5 KB of persistent state; on TF-M it's a few sectors of the journal more. A full store answers `CTAP2_ERR_KEY_STORE_FULL` (0x28). A constant, so a build can choose another number |
| Q2 | What a slot keeps of the user | **The ID, and `name` and `displayName` truncated to 64 bytes,** as CTAP 2.1 §6.1.2 allows, so that an account chooser can show them. No `icon` |
| Q3 | Where a non-resident credential keeps its credProtect level | **In its ID, under the MAC:** the ID becomes the nonce, a level byte and the tag, 49 bytes, and the tag covers the level, so it can't be changed. Pre-release, so IDs made before don't need to keep working |
| Q4 | getNextAssertion's 30-second timer | **None:** the VM has no clock. The pending assertions are session state, dropped by any other command, by a power-off and by a reset |
| Q5 | The user's identifying fields in getAssertion's answer | **As CTAP 2.0 says:** the user ID always for a discoverable credential, and `name` and `displayName` only with user verification and more than one account |

## 4. How it's proven

- **`examples/fido2/check.py`,** on all four backends, for every step: the new answers, the errors (a full store, credProtect refusals), and credentials surviving a restart through the state.
- **`tests/fido2_client_check.py`:** python-fido2's client registers a discoverable credential and signs in without an `allowList`, verified by its server; a credProtect level 3 credential that needs the PIN.
- **FIDO's conformance tools,** the whole CTAP2.0 module, at the end.
- **The TF-M checks** through CI: the image and its persistent size grow.

## 5. The steps

0. **Packed self-attestation.** Done, uncommitted with this plan.
1. **credProtect for non-resident credentials.** The ID with its level (Q3); makeCredential reads the extension and answers it in authData's extensions, with the ED flag, so authData gets a variable length; getAssertion refuses level 3 without user verification; getInfo lists `"extensions": ["credProtect"]`. Checks.
2. **Discoverable credentials.** The slots (Q1, Q2), filled by makeCredential with `rk: true` in a transaction, replacing a slot with the same RP and user ID; `CTAP2_ERR_KEY_STORE_FULL`; authenticatorReset empties them; getInfo says `rk: true`; the style's limits on persistent globals checked. Checks, a restart included.
3. **Assertions without an `allowList`.** getAssertion finds the RP's discoverable credentials, newest first, leaves out those whose credProtect level asks for verification it hasn't had, answers the first with `user` and `numberOfCredentials` (Q5), and keeps the rest for authenticatorGetNextAssertion (Q4). Checks; python-fido2's discoverable login.
4. **The end.** The conformance tools again, the metadata statement (`rk`, extensions), the README's section on them, and the figures that change: the FIDO2 image, its persistent size, and the TF-M partition's.

Each step ends with its checks passing, and is committed when the user asks; the branch goes to main through a pull request.

## 6. Risks

- **Persistent state on TF-M.** 4.5 KB more for FIDO2 makes its journal partition larger; a device keeps its old layout until the firmware is rebuilt, and an applet with another persistent size finds the journal for other partitions (`vm/tfm/README.md`). Expected, pre-release.
- **The tools' tests may need more than CTAP 2.0 gives,** such as credential management for discoverable credentials. What fails for that is listed at step 4, not built.
- **Stack and RAM:** sorting slots and the pending list are bounded by the slot count; measured at each step.

## 7. Not in this plan

- Credential management (CTAP 2.1 `authenticatorCredentialManagement`), `authenticatorSelection`, large blobs and the other CTAP 2.1 additions.
- Attestation with a certificate (*basic*).
- U2F (CTAP1).

## 8. Progress

**Step 0, 2026-12-11: done.** Packed self-attestation in `make-credential.card` (`self_attest`, `write_statement`), the check that the self-attestation verifies with the credential's own key, `basic_surrogate` in the metadata statement, the README. All four backends, and the full local run, pass.

**Step 1, 2026-12-11: done.** credProtect for non-resident credentials.
- **The credential ID** is the nonce, a level byte and the tag, 49 bytes; the tag is the MAC of the RP ID's hash, the nonce and the level, so a changed level isn't a credential. authData's credential data grows by a byte (`AUTH_LENGTH` 181).
- **makeCredential** reads `credProtect` (1 to 3; another number is `CTAP2_ERR_INVALID_OPTION`, a non-integer `CTAP2_ERR_UNEXPECTED_TYPE`); with it, authData gets the ED flag and `{"credProtect": level}` after the credential data, so its length varies. Without it the level is 1 and nothing is added. Unknown extensions are ignored.
- **A level-3 credential** isn't there without user verification: getAssertion finds no credential, and excludeList doesn't exclude it.
- **getInfo** lists `"extensions": ["credProtect"]`.
- **Files:** `extensions.card` (credProtect) and `attestation.card` (packed self-attestation) split out of `make-credential.card`, which had grown past the style's 250 lines; `write_auth_data` keeps 5 parameters.
- **Checks:** credProtect in `check.py` (each level, ED and the extension, a level-3 credential without and with the PIN, a changed level, invalid values, an unknown extension), on all four backends; the full local run; the guide's chapter 10 excerpts rebuilt, with a sentence on the level.
- **Image:** 28,055 bytes with debug information, against 26,362 after step 0.

**Step 2, 2026-12-11: done.** Discoverable credentials are kept.
- **`residents.card`:** 16 slots. A slot holds the RP ID's hash, the user's ID (at most 64 bytes; a longer one is `CTAP1_ERR_INVALID_LENGTH`), the credential ID and its place in the order made (`residents_made`, for step 3's newest-first order); the user's name and display name, cut to 64 bytes at a UTF-8 character's boundary, are in a second array, `resident_names`. A credential for the same RP and user ID takes the old one's slot; with no free slot, `CTAP2_ERR_KEY_STORE_FULL`. The slot's two parts and the count are written in one transaction.
- **Why two arrays:** the compiler takes the largest persistent variable as the largest atomic update, and one array of whole slots (16 × 282 bytes) is over the platform's 4,096; each half is about 2.3 KB. A compiler that bounded only the updates the program makes would allow one array; noted, not done.
- **makeCredential** accepts `rk: true` and keeps the credential after the authData is made; `getAssertion` still refuses the `rk` option, as CTAP requires. **getInfo** says `rk: true`. **authenticatorReset** empties the slots in its transaction.
- **Docs:** the README lists credProtect and discoverable credentials, and getAssertion without an allowList as left out for now; the metadata statement's getInfo gets `rk: true` and the `extensions` it lacked since step 1.
- **Checks:** a discoverable credential, a user ID of 65 bytes, 16 slots then key store full, the same account replacing its own, a non-resident credential with the store full, the store kept over a power cycle, reset emptying it; all four backends and the full local run pass. The cut of a long name is checked in step 3, where getAssertion returns it.
- **Image:** 31,015 bytes with debug information; persistent state 4,522 bytes; stack 1,393.

**Step 3, 2026-12-13: done.** Assertions without an allowList, and getNextAssertion.
- **`discoverable.card`:** without an allowList, getAssertion lists the RP's slots in session state (`pending_slots`, sorted newest first by `created` as each is added), leaving out credProtect levels 2 and 3 without user verification (§12.1), and answers the first; authenticatorGetNextAssertion (0x08) answers the next, or `CTAP2_ERR_NOT_ALLOWED` (0x30) when none is left. The dispatcher drops the list for every other command; a power-off drops it with the session (Q4). The client data hash and the flags are kept with the list.
- **The answer** adds `4: user` and, on the first answer of more than one, `5: numberOfCredentials`; the map head, one byte, is written again in place. The user is `{"id"}`, with `name` and `displayName` (those that were given) only with user verification and more than one account (Q5).
- **Small changes:** `hash_rp_id` in `credentials.card`, shared by makeCredential and getAssertion (getAssertion had grown past AS-2's 40 lines); `find_credential` folded into getAssertion; `CtapNotAllowed`.
- **Checks:** in `check.py`, newest first with the count only on the first answer, signatures and the counter, 0x30 after the last, after another command and after a power cycle, an account made again moving to the front, credProtect 2 and 3 hidden without UV, an allowList keeping no list; with the PIN, names cut to 64 bytes (a display name cut before a split two-byte character), level 3 listed, the names absent for one account. python-fido2 logs in without an allowList, gets both accounts newest first, and its server verifies the assertion, through both its devices. All four backends and the full local run pass.
- **Guide:** chapter 10's file table had fallen behind (it said six files, about 780 lines, from before the applet was split into short functions); it now lists the 14 files, and its getAssertion prose says where a request without a list goes. Excerpts rebuilt.
- **Image:** 34,255 bytes with debug information; session state 90 bytes; stack 1,393.

**Step 4, 2026-12-13: done.** The conformance tools again, and the figures.
- **First run:** every test that makes a credential failed with `6D00`. With packed attestation (step 0) makeCredential's answer passed 256 bytes, and the tools fetch the rest with GET RESPONSE in CTAP's class, `80 C0`, which the virtual card took only as `00 C0` (interindustry). libfido2 sends it the same way; python-fido2 sends `00 C0`. **Fix:** the virtual card (`src/cardlang/card/iso7816.py`) also takes `80 C0` while an answer waits; with nothing waiting, `80 C0` is the applet's. Its README's table says so; `tests/card_check.py` checks both. The language and the profile don't change (BP-49 leaves the class to the platform), and the VMs never see the framing.
- **Second run** (CTAP2.0 Authenticator Tests, 1.9.3.5): 113 passed, 0 failed, 45 skipped as not applicable (HID, BLE, hmac-secret, built-in UV, x5c and ECDAA, displays, optional metadata fields). Among those passed: NFC-1 P-1 to P-4 and F-1 to F-4, packed self-attestation, Discoverable Credentials P-1 to P-3 (P-2 walks three credentials with getNextAssertion), CredProtect P-1 to P-3. Before WP17: 102 of 105.
- **Metadata statement:** `rk: true` and `extensions` since step 2; reloaded in the tools for this run.
- **Figures** (`vm/tfm/README.md`): FIDO2's image without debug information 11,460 bytes (8,458 before), the three applets 23,517, debug information 48,440; the applets' arena 2,932 bytes (FIDO2's session 33 → 90 and stack 928 → 1,393, each rounded to 8, by the partition's rule). The secure image's flash, 164 KB, is the measured 161 KB plus the images' 3,002 bytes, not a new measurement; RAM doesn't change, the arena being a fixed setting. The partition's deepest C stack (1,560 bytes) comes from the TF-M suite, which runs in CI, not here.
- **Not run here:** the TF-M build and suite (CI); FIDO2's persistent state, 4,522 bytes, needs a larger journal partition, sized from the images at start.

**WP17 done.** The branch `fido2-conformance` holds the strict parsing, then steps 0 to 4; it goes to main through a pull request when the user asks.
