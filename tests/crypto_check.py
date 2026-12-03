"""The test-only crypto (src/cardlang/platform/testcrypto.py) against an independent implementation, `cryptography`.

The reference interpreter and the Python VM compute with the test crypto, and the conformance tests check them against
published vectors. This adds random inputs: AES-GCM and AES-CBC, with both key sizes, are compared with `cryptography`
byte for byte, and every GCM tag fails after any change to the ciphertext, the tag, the associated data or the nonce.

Usage: uv run python -I tests/crypto_check.py .
"""
import sys, random
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cardlang.platform import testcrypto as tc

rng = random.Random(15)                     # repeatable
def rand(n): return bytes(rng.getrandbits(8) for _ in range(n))

results = []
def check(name, cond, detail=""):
    results.append(bool(cond)); print(("PASS " if cond else "FAIL ") + name + ("" if cond else " | " + str(detail)))

def gcm_checks(size, rounds=150):
    wrong = []
    for i in range(rounds):
        key, nonce = rand(size), rand(12)
        aad, plain = rand(rng.choice([0, 1, 15, 16, 17, 40])), rand(rng.choice([0, 1, 15, 16, 17, 64, 100]))
        ours = bytes(tc.aes_gcm(key, nonce, aad, plain))
        if ours != AESGCM(key).encrypt(nonce, plain, aad): wrong.append(("encrypt", i)); continue
        if bytes(tc.aes_gcm(key, nonce, aad, ours, decrypt=True)) != plain: wrong.append(("decrypt", i)); continue
        at = rng.randrange(len(ours))
        changed = ours[:at] + bytes([ours[at] ^ (1 << rng.randrange(8))]) + ours[at + 1:]
        if tc.aes_gcm(key, nonce, aad, changed, decrypt=True) is not None: wrong.append(("changed data", i))
        if aad and tc.aes_gcm(key, nonce, aad[:-1] + bytes([aad[-1] ^ 1]), ours, decrypt=True) is not None:
            wrong.append(("changed aad", i))
        if tc.aes_gcm(key, nonce[:-1] + bytes([nonce[-1] ^ 1]), aad, ours, decrypt=True) is not None:
            wrong.append(("changed nonce", i))
    check(f"AES-{size * 8}-GCM: {rounds} random messages match cryptography, and every change fails the tag", not wrong, wrong[:3])

def cbc_checks(size, rounds=60):
    wrong = []
    for i in range(rounds):
        key, iv, plain = rand(size), rand(16), rand(16 * rng.randint(1, 6))
        e = Cipher(algorithms.AES(key), modes.CBC(iv)).encryptor()
        if bytes(tc.aes_cbc(key, iv, plain)) != e.update(plain) + e.finalize(): wrong.append(i)
        elif bytes(tc.aes_cbc(key, iv, tc.aes_cbc(key, iv, plain), decrypt=True)) != plain: wrong.append(i)
    check(f"AES-{size * 8}-CBC: {rounds} random messages match cryptography, both ways", not wrong, wrong[:3])

def main():
    for size in (16, 32):
        gcm_checks(size)
        cbc_checks(size)
    print("ALL PASS" if all(results) else "FAILURES")
    return all(results)

if __name__ == "__main__":
    sys.exit(0 if main() else 1)
