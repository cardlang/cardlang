# WP15 — AES-GCM in the Base Profile

Planned 2026-11-29, at the user's request. The profile's only cipher is AES-CBC, so an applet that needs authenticated encryption has to build it as encrypt-then-MAC from AES-CBC and HMAC. The device vault's sealed storage (WP14) was going to do that, and it's error-prone and slower, and in the user's words, heresy. WP15 adds AES-GCM, with 128-bit and 256-bit keys, as two one-shot APIs. The device vault then seals with AES-256-GCM.

There's no version bump and no freeze (pre-alpha, V-51): the profile, the HAL and the bytecode's native table grow in place.

## 1. Decisions

| # | Question | Decision |
|---|---|---|
| G1 | The APIs' shape | **The tag is appended.** `card.crypto.encrypt_aead` writes the ciphertext followed by the 16-byte tag, and `card.crypto.decrypt_aead` takes the ciphertext followed by the tag, as the PSA API does |
| G2 | A tag that doesn't verify | **A new `CardError`, `AuthenticationFailed` (`0x0022`),** last in BP-8's order of precedence, after `Capacity`. Nothing is written, so no plaintext is released before its tag is verified |
| G3 | The nonce | **The caller's, 12 bytes.** Any other length is `Malformed`. Never reusing a nonce with a key is the applet's job, as in every GCM API |
| G4 | Scope | **One-shot only, with a 16-byte tag,** for `Aes128` and `Aes256` keys. Shorter tags and multi-part AEAD can come when an applet needs them |

## 2. The profile

**Types** (`platform/base-types.card`): a new enum, beside `CipherAlgorithm`:

```
enum AeadAlgorithm {
    AesGcm;
}
```

The key's type gives the key size: an `Aes128` key means AES-128-GCM, and an `Aes256` key means AES-256-GCM. That's how the PSA API works, and how `AesCbcNoPadding` already treats key sizes. One member, rather than `AesGcm128` and `AesGcm256`, keeps the key type the only place a size is stated.

**APIs** (`platform/base-catalog.txt`, appended):

```
api card.crypto.encrypt_aead
    params      key: u32, alg: AeadAlgorithm, nonce: ref u8[], aad: ref u8[], plaintext: ref u8[], output: inout u8[]
    payload     u32
    transaction immediate
    errors      NotFound, WrongResourceType, Malformed, Capacity
    resources   uses Key(key)
    on-failure  nothing changes (BP-7)
    permission  -
    summary     Write the AES-GCM ciphertext of plaintext followed by its 16-byte tag (BP-29).

api card.crypto.decrypt_aead
    params      key: u32, alg: AeadAlgorithm, nonce: ref u8[], aad: ref u8[], input: ref u8[], output: inout u8[]
    payload     u32
    transaction immediate
    errors      NotFound, WrongResourceType, Malformed, Capacity, AuthenticationFailed
    resources   uses Key(key)
    on-failure  nothing changes (BP-7)
    permission  -
    summary     Verify input's 16-byte tag and write the plaintext of the ciphertext before it (BP-29).
```

**The rules** (`platform/base-profile.md`):
- **BP-29's table of one-shot operations** gets both APIs. The payload is the bytes written: the plaintext's length plus 16 when encrypting, and the input's length minus 16 when decrypting.
- **Errors:**
  - `WrongResourceType` for a key that isn't `Aes128` or `Aes256`;
  - `Malformed` for a nonce that isn't 12 bytes, or an input to `decrypt_aead` shorter than 16 bytes;
  - `Capacity` for an output view too short;
  - `AuthenticationFailed` for a tag that doesn't verify.
- **Lengths:** the plaintext, the input and the associated data may each be empty, and each may be up to the request's size (BP-48).
- **The algorithm table** gets `AeadAlgorithm.AesGcm`, "AES in GCM mode (NIST SP 800-38D), 96-bit nonce, 128-bit tag, with an `Aes128` or `Aes256` key".
- **The `CardError` table** gets `AuthenticationFailed` | `0x0022` | "A message whose authentication tag doesn't verify".
- **BP-8's order** becomes `NotFound`, `AlreadyExists`, `WrongResourceType`, `InvalidState`, `Unsupported`, `Malformed`, `Capacity`, `AuthenticationFailed`. A decryption is verified only when everything else about the call is right.
- **Constant time:** the tag comparison, and everything else about a decryption, takes time that doesn't depend on the key, the plaintext or how many tag bytes match (PLT-31, HAL-29).
- **Its errors and codes** reach the host as any other `CardError` (BP-51, BP-53).

## 3. The VM

- **Natives:** `card.crypto.encrypt_aead` and `card.crypto.decrypt_aead` are appended to the native table as 37 and 38 (`vm/bytecode.md`, a new BC decision as BC-32 did for 35 and 36). Nothing else in the bytecode changes.
- **The HAL** (`vm/hal.md` HAL-25, `vm/c/include/cl_hal.h`):

  ```
  cl_status cl_hal_aead(cl_hal *hal, uint32_t key, cl_aead_alg alg, cl_direction direction,
                        const cl_in *nonce, const cl_in *aad, const cl_in *input, cl_out *output);
  ```

  It's one call for both directions, as `cl_hal_cipher` is. It returns `CL_AUTH_FAILED`, a new status the native library maps to `AuthenticationFailed`. HAL-8 holds: on any failure, nothing is written. A HAL that decrypts into its own buffer copies the plaintext out only after the tag verifies.
- **The native library** checks what it can before calling the HAL (HAL-10): the key's existence and type, the nonce's length, the input's minimum length and the output's capacity.

## 4. The backends

- **Test crypto** (`src/cardlang/platform/testcrypto.py`): `aes_gcm(key, nonce, aad, data, decrypt)`, in the standard library only, as the rest of that module is. It uses the existing AES block function with a GHASH of its own. Not constant-time, like everything there.
- **The reference interpreter and the Python VM:** the two natives, through the test crypto.
- **The C VM:** the natives, and `cl_hal_aead` in the host HAL through the PSA API (`psa_aead_encrypt`, `psa_aead_decrypt` with `PSA_ALG_GCM`). Mbed TLS 3.6, as the C VM's build fetches it, includes GCM.
- **VM10's TF-M HAL** maps the same call to TF-M's crypto service, which is also PSA.

## 5. The checks

- **Known answers:** a runtime conformance test (`run-0NN-aes-gcm`) imports known keys and encrypts and decrypts the published GCM test cases (from McGrew and Viega's GCM specification, and the NIST examples) for AES-128 and AES-256. That covers an empty plaintext, associated data only, and a plaintext with associated data. The tests run on all three backends.
- **Failures:**
  - a changed ciphertext byte, a changed tag byte, changed associated data and a wrong key, each giving `AuthenticationFailed`, with nothing written;
  - a nonce of 11 or 13 bytes, and an input shorter than 16 bytes, giving `Malformed`;
  - an output view too short, giving `Capacity`;
  - the wrong key type, giving `WrongResourceType`.
- **Valid and invalid programs:** the type checker refuses an `AeadAlgorithm` where a `CipherAlgorithm` belongs, and the reverse.
- **Independent values:** the test vectors are published. The check also cross-checks `testcrypto.aes_gcm` against `cryptography`'s AES-GCM on random inputs, so the test crypto isn't checked only against itself.
- **`profilecheck.py`, `guide_reference.py --check`** (the guide's platform reference is regenerated) and the extension's completion, which reads the profile, all follow from the profile's files.

## 6. The steps

1. **The profile:** types, catalog, rules, the `CardError` entry and BP-8, and the reference regenerated.
2. **Test crypto,** with the cross-check against `cryptography`.
3. **The interpreter and the Python VM,** with the conformance test.
4. **The C VM:** natives, HAL, and the host HAL on PSA.
5. **The device vault's plan (WP14)** switches sealing to AES-256-GCM, with the blob's header as associated data: the format byte, the counter number and the counter value.

Each step ends with `run_checks` passing, and is committed on its own when the user asks.

## 7. Progress

**Steps 1 to 4 built 2026-11-29.**
- **The profile:** `AeadAlgorithm.AesGcm`, `card.crypto.encrypt_aead` and `decrypt_aead`, `CardError.AuthenticationFailed` (`0x0022`) last in BP-8, and BP-29's rules. `profilecheck.py` passes (12 errors, 14 types, 38 catalog entries), and the guide's platform reference is regenerated.
- **The test crypto:** `testcrypto.aes_gcm`, in the standard library only. `tests/crypto_check.py`, a new row of `run_checks`, compares it with `cryptography` on random inputs, together with AES-CBC, and checks that every change fails the tag.
- **The backends:**
  - the interpreter and the Python VM have both natives, with the output's capacity checked before the tag;
  - the C VM has natives 37 and 38, and a single `BASE_NATIVES` count replaces three separate bounds, one of which (`cl_native_known`) was missed at first;
  - `cl_hal_aead` and `CL_ERR_AUTH_FAILED` are in `cl_hal.h`, and the host HAL uses PSA's one-shot AEAD calls. It checks the output's capacity before decrypting, because BP-8 now puts `Capacity` before `AuthenticationFailed`;
  - `vm/hal.md` (HAL-10, HAL-25 and the catalog map) and `vm/bytecode.md` (BC-32's table and the change log) say so.
- **The conformance tests:**
  - `run-034-aes-gcm` runs GCM test cases 1, 2, 4, 13, 14 and 16 from McGrew and Viega, both ways. It checks that a changed ciphertext, tag, associated data, nonce or key fails, and each error in BP-8's order, including `Capacity` before the tag. It passes on interp, pyvm and cvm;
  - `valid/plt-012-aead` turns a failed tag into an applet error with `match`;
  - `invalid/plt-119` and `plt-120` mix up `CipherAlgorithm` and `AeadAlgorithm` (CE-EXP-1).

Step 5, the device vault, is WP14's sealing step. Its plan already seals with AES-256-GCM.

The full suite found two things:
- **A step name outside `devel/`:** "WP15" had gone into `isa.py`'s comment and `vm/bytecode.md`'s change log, and is gone from both.
- **Pinned counts:** `semantic_check.py` pinned the catalog at 36 APIs and `CardError` at 11 members. It now takes them from the native list and from the profile's table, so a profile that grows doesn't break it.

All 54 rows of `run_checks` pass.
