# WP18: FIDO2 hmac-secret

**Status: planned on 2026-12-14,** at the user's request, after WP17. The user took every recommendation of §3 the same day.

## 1. The goal

The FIDO2 example supports the **hmac-secret extension** (CTAP 2.1 §12.5): a platform gets a secret scoped to a credential, `HMAC-SHA-256(CredRandom, salt)`, without the authenticator ever revealing `CredRandom`. Password managers and disk unlocking use it. It is the last piece of the conformance tools' "full feature profile" (clientPIN, hmac-secret, discoverable credentials), and the 7 HMAC-Secret tests that were skipped in WP17's run pass.

It stays CTAP 2.0 (`FIDO_2_0`) over NFC, with the PIN as its only user verification, and works for non-resident and discoverable credentials alike, as the extension requires.

## 2. What the extension asks, and what the applet has

**The extension (§12.5):**
- **getInfo** lists `"hmac-secret"` in `extensions`.
- **makeCredential** with `"hmac-secret": true`: the authenticator associates CredRandom with the credential and answers `"hmac-secret": true` in authData's extensions. CTAP 2.1 has two, CredRandomWithUV and CredRandomWithoutUV, and says to make them for every credential, asked or not.
- **getAssertion** with `"hmac-secret": {1: keyAgreement, 2: saltEnc, 3: saltAuth, 4: pinUvAuthProtocol (optional, default 1)}`:
  - `up: false` is `CTAP2_ERR_UNSUPPORTED_OPTION`;
  - a shared secret from the platform's key, as in clientPIN; `saltAuth` must verify against `saltEnc`, or `CTAP2_ERR_PIN_AUTH_INVALID`;
  - the decrypted salts must be 32 or 64 bytes, or `CTAP1_ERR_INVALID_PARAMETER`;
  - `output1 = HMAC-SHA-256(CredRandom, salt1)`, and `output2` for `salt2`, with CredRandomWithUV when the assertion has UV, CredRandomWithoutUV otherwise;
  - authData's extensions get `"hmac-secret": encrypt(shared secret, output1 [|| output2])`, with the ED flag.

**The applet already has:**
- The PIN protocols one and two (`pin.card`): `derive_shared_secret` (ECDH with the session's key-agreement key, then the protocol's KDF), `verify_param`, `decrypt_secret`, `encrypt_secret`. hmac-secret uses them as they are.
- authData extensions on makeCredential, with the ED flag (credProtect, WP17); getAssertion's extensions map is checked and otherwise ignored.
- Stateless credentials: the key is derived from the ID's nonce under a persistent HMAC key. Two persistent keys (`MAC_KEY`, `DERIVE_KEY`) of the 8 TF-M allows each applet.
- getAssertion signs a fixed 37-byte authData (`ASSERTION_AUTH_LENGTH`, `SIGNED_LENGTH`); getNextAssertion keeps its list in session state.

## 3. Questions

| | Question | Options | Recommendation |
|---|---|---|---|
| Q1 | Where CredRandom comes from | (a) **derived,** like the credential's key: from a new persistent HMAC key, generated at install and at authenticatorReset, over the RP ID's hash, the nonce and a UV byte; (b) random, stored per credential | **(a):** credentials stay stateless, every credential has it (the spec's "SHOULD"), the ID doesn't change, and reset invalidates the secrets with the credentials. A third persistent key, of 8 on TF-M |
| Q2 | How the outputs are computed | (a) **as written:** CredRandom derived into a buffer, imported as a Command key, then `HMAC(CredRandom, salt)`; (b) one MAC under the persistent key over the RP ID's hash, nonce, UV byte and salt | **(a):** the code reads like §12.5, and CredRandom's bytes live only in a frame that is erased when it ends (PLT-35), as the derived private key does today. (b) gives outputs no one can tell apart, with one MAC fewer, but needs an argument in a comment instead of matching the spec |
| Q3 | One CredRandom or two | (a) **two,** with and without UV, as CTAP 2.1; (b) one, as CTAP 2.0 | **(a):** a platform can't get the UV secret without the PIN. The applet still says `FIDO_2_0`, and a CTAP 2.0 platform sees one secret per UV state; if the conformance tools expect the same output with and without the PIN, step 4 says so and we decide then |
| Q4 | getNextAssertion with hmac-secret | (a) **the same outputs for each credential:** the platform's point, the protocol and the decrypted salts kept with the pending list in session state, and the ECDH done again per assertion; (b) no extension output after the first | **(a):** the platform asked for the secret of whichever account the user picks. About 130 bytes of session state more; no shared secret is kept, only what was in the request |

## 4. How it's proven

- **`examples/fido2/check.py`,** on all four backends: the extension in getInfo; makeCredential's answer (alone and with credProtect, in canonical order); for both PIN protocols and one or two salts, outputs that **decrypt** with the shared secret, are **stable** for a credential and a salt, **differ** between credentials, salts and UV states, and are the same through getNextAssertion (CredRandom never leaves the authenticator, so the check can't compute them itself); the errors (`up: false`, a wrong `saltAuth`, salts of the wrong length, a missing field, wrong types); a reset changing the outputs.
- **`tests/fido2_client_check.py`:** python-fido2's `HmacSecretExtension`, through both devices: the same salt gives the same secret twice, and a different one for another credential.
- **FIDO's conformance tools,** the CTAP2.0 module again: the HMAC-Secret tests, and nothing that passed before failing.
- **The TF-M checks** through CI: a third persistent key, a bigger image.

## 5. The steps

1. **makeCredential and getInfo.** The new persistent key (install, reset), read `"hmac-secret"` (a boolean, else `CTAP2_ERR_UNEXPECTED_TYPE`), answer it in authData's extensions next to credProtect, getInfo's list. Checks.
2. **getAssertion.** Read and check the extension's input; the shared secret, `saltAuth`, the salts; CredRandom and the outputs (Q1–Q3); authData with extensions, so the signed data gets a variable length, on both the allowList and the discoverable path. Checks.
3. **getNextAssertion** (Q4), and python-fido2's client. Checks.
4. **The end.** The conformance tools; the metadata statement (`extensions`); the README; the guide's chapter 10 excerpts if the quoted code changed; the figures (image, stack, session; TF-M's keys and partition).

Each step ends with its checks passing, and is committed when the user asks; the branch goes to main through a pull request.

## 6. Risks

- **The conformance tools and two CredRandoms** (Q3): if a test compares outputs with and without the PIN, it fails; we'd then choose between CTAP 2.0's single secret and a known failure.
- **Response size:** an assertion grows by up to about 100 bytes (two encrypted outputs with protocol two's IV, plus the map); still far below the 1280-byte message limit.
- **Session state and stack:** Q4 adds about 130 bytes of session state; the ECDH and the extra buffers add to the deepest stack. Measured at each step.
- **The style's limits:** getAssertion's files are near their lengths; hmac-secret goes in a file of its own.

## 7. Not in this plan

- CTAP 2.1's other extensions (credBlob, largeBlobKey, minPinLength) and `hmac-secret-mc` (CTAP 2.2).
- Built-in user verification.
- Credential management, U2F, attestation with a certificate.

## 8. Progress

**Step 1, 2026-12-14: done.** makeCredential and getInfo.
- **A third persistent key,** `HMAC_SECRET_KEY` (identifier 8), generated with the other two by `generate_secret_keys` at installation and, after `delete_secret_keys`, at authenticatorReset (`credentials.card`). Their kind is one constant, `SECRET_KEY_SPEC`.
- **makeCredential** reads the extensions into a struct, `Extensions` (the credProtect level and hmac-secret), which keeps `make_credential` within its locals. `"hmac-secret"` must be a Boolean (else `CTAP2_ERR_UNEXPECTED_TYPE`); `true` adds `"hmac-secret": true` to authData's extensions, after credProtect, in CTAP's canonical order; `false` adds nothing. `EXTENSIONS_LENGTH` 27.
- **getInfo** lists `["credProtect", "hmac-secret"]`. Until step 2, getAssertion ignores the extension's input; the branch isn't merged before then.
- **Checks:** the answer alone and with credProtect (their order in the bytes), `false`, a non-Boolean; the unknown-extension check now uses `largeBlobKey`. All four backends and the full local run pass. The guide's chapter 10 quotes `credentials.card`'s first comment; its excerpts are rebuilt, and its prose says three keys.
- **Image:** 35,161 bytes with debug information (34,255 before); stack 1,407.

**Step 2, 2026-12-14: done.** getAssertion.
- **`hmac-secret.card`** (new): `read_hmac_secret` reads the input into session state, `hmac_request` (the protocol, the platform's point, the decrypted salts): the three required fields (`CTAP2_ERR_MISSING_PARAMETER`), a map (`CTAP2_ERR_UNEXPECTED_TYPE`), `up` (`CTAP2_ERR_UNSUPPORTED_OPTION`), the shared secret, `saltAuth` (`CTAP2_ERR_PIN_AUTH_INVALID`), then the salts' length, 32 or 64 (`CTAP1_ERR_INVALID_PARAMETER`). `write_hmac_secret` gives authData's extensions: `compute_outputs` derives CredRandom, `HMAC(HMAC_SECRET_KEY, rpIdHash || nonce || uv)`, imports it as a Command key, `CRED_RANDOM_KEY` (9), for the HMACs of the salts, and deletes it; then the shared secret again, from the kept point, to encrypt them.
- **Four keys at a time:** the TF-M HAL holds at most four volatile and Command keys, and the session has two (`KA_KEY`, `TOKEN_KEY`). So each key is deleted when it's done: the shared secret after the salts are opened, CredRandom after its HMACs, the shared secret's HMAC half before encrypting, its AES half after. The shared secret is agreed twice in a first assertion; that's the price of one path for getAssertion and getNextAssertion. The TF-M checks in CI run these checks with the real limit.
- **authData has a variable length:** `assertion_auth` writes rpIdHash, flags, the counter, and the ED flag and extensions when asked for; `answer_assertion` keeps its parameters and calls it, so both callers stay as they were. `SIGNED_MAX_LENGTH` = 37 + 95 + 32.
- **`agree_shared_secret`** split out of `derive_shared_secret` (`pin.card`), to agree from a kept point. `forget_pending` also ends `hmac_request`; `list_residents` no longer calls it, since getAssertion's discoverable path needs the input it just read (found by the checks).
- **getNextAssertion already answers with the outputs,** through the same `answer_assertion`; step 3 checks it.
- **Checks,** for each PIN protocol: one salt and two, the signature over the longer authData, the same output again, different outputs for another salt, another credential and with the PIN (CredRandomWithUV), a credential made without the extension, the discoverable path; `up: false`, a wrong `saltAuth`, 48 bytes of salts, no `saltAuth`, an input that isn't a map. All four backends and the full local run pass. Chapter 10's excerpts rebuilt, and its prose names `assertion_auth`.
- **Image:** 38,420 bytes with debug information (35,161 after step 1); session state 228 bytes (90); stack 1,407.

**Step 3, 2026-12-14: done.** getNextAssertion and python-fido2.
- **getNextAssertion** needed no new code: step 2's `answer_assertion` path gives each credential of the list its own outputs, from the input kept in `hmac_request` and a shared secret agreed again from the kept point (Q4).
- **`check.py`,** for each PIN protocol: three discoverable credentials, getAssertion without an allowList then getNextAssertion twice; each answer's output is the one an allowList assertion gives for that credential, newest first. The allowList assertions come after the list, since any other command, getKeyAgreement too, ends it.
- **`tests/fido2_client_check.py`:** python-fido2 offers hmac-secret to clients as WebAuthn's `prf` extension, by default. A credential registered with `prf` reports it enabled; three logins, each verified by python-fido2's server, give the same secret for the same input and another for another. Through both its devices.
- All four backends and the full local run pass.

**Step 4, 2026-12-14: done.** The conformance tools, the documents and the figures.
- **The tools** (CTAP2.0 Authenticator Tests, 1.9.3.5), now with the *full feature profile* ticked: **119 passed, 1 failed, 38 skipped.** All seven HMAC-Secret tests pass (P-1 to P-4, F-1 to F-3), as do the discoverable-credential and credProtect suites. The failure, NFC-1 P-1, never reaches the applet: Windows refuses the tools' first SELECT with `SCardTransmit: the smart card has been reset` (0x80100068), in three runs in a row, after the card had been restarted for the previous run's replug or after the tools' Reset Devices; it passed in WP17's run. The first run also had GetRetries P-3 time out, because its replug dialog waited too long; it passes when the card is back before OK is clicked.
- **Two CredRandoms (Q3)** passed the tools: their HMAC-Secret tests don't compare outputs with and without the PIN.
- **Metadata statement:** `extensions` lists hmac-secret. **README:** the extension, the files table, the conformance result.
- **Figures** (`vm/tfm/README.md`): FIDO2's image without debug information 12,760 bytes (11,460), the three applets 24,817, debug information 51,324; the arena 3,076 bytes (FIDO2's session 228, stack 1,407); flash about 165 KB, the measured 161 KB plus the images grown since, not a new measurement. TF-M's checks, with the four-key limit, run in CI.
- Full local run: 78 rows pass.

**WP18 done.**
