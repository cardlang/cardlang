"""Independent check of the device-vault example applet.

Builds examples/device-vault, runs a provisioning-then-use session through a harness backend over the raw binding,
and checks every response with code of its own: a small CBOR codec, and `cryptography` to parse the certificate
signing request, verify the vault's signatures and sign the backend's commands. None of the applet's logic is reused.

Usage: uv run python -I examples/device-vault/check.py . [--backend NAME]      (default: interp, the reference interpreter)
"""
import sys, pathlib, hashlib, os
from cardlang import layout
from cardlang.harness import scenario
BACKEND, ARGS = scenario.take_backend(sys.argv[1:])
ROOT = pathlib.Path(ARGS[0]).resolve() if ARGS else layout.at().root
from cardlang.front.lexcheck import lex
from cardlang.front import grammar, project
from cardlang.harness import backends
from cryptography import x509
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature, encode_dss_signature
from cryptography.x509.oid import NameOID

ATTEST_LABEL = b"CardLang device-vault attest v1"
COMMAND_LABEL = b"CardLang device-vault command v1"

# The applet's errors (VaultError), by code.
MALFORMED, UNSUPPORTED, NOT_PROVISIONED, LOCKED, NO_BACKEND_KEY, BAD_COUNTER, EXHAUSTED, NOT_HIGHER, BAD_BLOB, \
    ROLLED_BACK, BAD_SIGNATURE, REPLAYED, TOO_SMALL = range(1, 14)

# ------------------------------------------------------------------ a small, independent CBOR codec (RFC 8949)
def head(major, n):
    if n < 24: return bytes([major << 5 | n])
    for extra, size in ((24, 1), (25, 2), (26, 4)):
        if n < 1 << (8 * size): return bytes([major << 5 | extra]) + n.to_bytes(size, "big")
    raise ValueError(n)

def enc(v):
    if isinstance(v, bool): return bytes([0xF5 if v else 0xF4])
    if isinstance(v, int): return head(0, v)
    if isinstance(v, bytes): return head(2, len(v)) + v
    if isinstance(v, str): b = v.encode(); return head(3, len(b)) + b
    if isinstance(v, dict): return head(5, len(v)) + b"".join(enc(k) + enc(x) for k, x in v.items())
    raise TypeError(v)

def dec(data, i=0):
    """Decode one item at i; returns (value, next position)."""
    b = data[i]; major, low = b >> 5, b & 31; i += 1
    if low < 24: n = low
    else: size = {24: 1, 25: 2, 26: 4}[low]; n = int.from_bytes(data[i:i + size], "big"); i += size
    if major == 0: return n, i
    if major == 2: return bytes(data[i:i + n]), i + n
    if major == 3: return bytes(data[i:i + n]).decode(), i + n
    if major == 5:
        out = {}
        for _ in range(n):
            k, i = dec(data, i); out[k], i = dec(data, i)
        return out, i
    if major == 7 and low in (20, 21): return low == 21, i
    raise ValueError(f"unexpected CBOR byte {b:02x}")

def decode_all(data):
    v, i = dec(data); assert i == len(data), "trailing bytes"; return v

# ------------------------------------------------------------------ the session
results = []
def check(name, cond, detail=""):
    results.append(bool(cond)); print(("PASS " if cond else "FAIL ") + name + ("" if cond else " | " + str(detail)))

class Vault:
    def __init__(self):
        d = layout.at(ROOT).examples / "device-vault"
        files = project.program_files(d)
        g = grammar.load_grammar()
        for f in files:
            assert g.recognize(lex(f.read_bytes()))[0], f"{f.name} does not derive from Annex A"
        self.card = backends.build(BACKEND, files, "raw")
        assert self.card.install()[0] == "ok"; self.card.session_start()

    def call(self, code, request=None, capacity=2048, raw=None):
        """Send a command; returns ("ok", decoded map or None), ("err", code or CardError name), or the outcome."""
        body = raw if raw is not None else (enc(request) if request is not None else b"")
        out = self.card.command(list(bytes([code]) + body), capacity)
        if out[0] == "ok": return ("ok", decode_all(bytes(out[1])) if out[1] else None)
        if out[0] == "err": return ("err", out[2])
        return out

    def ok(self, code, request=None):
        out = self.call(code, request)
        assert out[0] == "ok", f"command {code:02x}: {out}"
        return out[1]

    def power_cut(self, code, request=None):
        """Cut the power during the command's commit, then power on again; returns the command's outcome."""
        self.card.interrupt_next_commit()
        out = self.card.command(list(bytes([code]) + (enc(request) if request is not None else b"")), 2048)
        self.card.session_start()
        return out

def err(code): return ("err", code)

def public_key(point):
    return ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), point)

def verifies(key, signature, message, digest=False):
    try:
        if digest:
            from cryptography.hazmat.primitives.asymmetric.utils import Prehashed
            key.verify(signature, message, ec.ECDSA(Prehashed(hashes.SHA256())))
        else:
            key.verify(signature, message, ec.ECDSA(hashes.SHA256()))
        return True
    except InvalidSignature:
        return False

def point_of(private):
    from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
    return private.public_key().public_bytes(Encoding.X962, PublicFormat.UncompressedPoint)

def signed_command(backend, device_point, sequence, payload):
    message = COMMAND_LABEL + device_point + sequence.to_bytes(4, "big") + payload
    return {1: payload, 2: sequence, 3: backend.sign(message, ec.ECDSA(hashes.SHA256()))}

# ------------------------------------------------------------------ provisioning
def provisioning_checks(v, backend):
    info = v.ok(0x01)
    check("getInfo before the lock: version, not locked, no signatures, 8 counters",
          info == {1: "device-vault 1", 2: False, 3: 0, 4: 8}, info)
    point = v.ok(0x02)[1]
    check("getPublicKey: a 65-byte point on P-256", len(point) == 65 and point[0] == 4 and public_key(point) is not None)
    device = public_key(point)

    csr_der = v.ok(0x03, {1: "sensor-0042"})[1]
    csr = x509.load_der_x509_csr(csr_der)
    check("makeCsr: a valid PKCS#10 request, signed by the device key",
          csr.is_signature_valid and csr.public_key().public_numbers() == device.public_numbers())
    check("makeCsr: the subject is the common name given",
          csr.subject.get_attributes_for_oid(NameOID.COMMON_NAME)[0].value == "sensor-0042")
    check("makeCsr: ECDSA with SHA-256", csr.signature_hash_algorithm.name == "sha256")
    long_name = v.ok(0x03, {1: "n" * 64})[1]
    check("makeCsr: a 64-byte name, with long DER lengths", x509.load_der_x509_csr(long_name).is_signature_valid)
    check("makeCsr: an empty name is Malformed", v.call(0x03, {1: ""}) == err(MALFORMED))
    check("makeCsr: a 65-byte name is Malformed", v.call(0x03, {1: "n" * 65}) == err(MALFORMED))
    check("makeCsr: a byte string for the name is Malformed", v.call(0x03, {1: b"sensor"}) == err(MALFORMED))
    check("makeCsr: no name is Malformed", v.call(0x03) == err(MALFORMED))

    for code, name in ((0x04, "sign"), (0x05, "attest"), (0x10, "seal"), (0x11, "unseal"), (0x20, "readCounter"),
                       (0x21, "incrementCounter"), (0x22, "raiseCounter"), (0x32, "verifyCommand")):
        check(f"{name} before the lock is NotProvisioned", v.call(code, {1: 0}) == err(NOT_PROVISIONED))
    check("lock without a backend key is NoBackendKey", v.call(0x31) == err(NO_BACKEND_KEY))
    check("setBackendKey: a point not on the curve is Malformed",
          v.call(0x30, {1: point_of(backend)[:64] + bytes([point_of(backend)[64] ^ 1])}) == err(MALFORMED))
    check("setBackendKey: a 64-byte key is Malformed", v.call(0x30, {1: point_of(backend)[:64]}) == err(MALFORMED))

    # A power cut while the backend key is set leaves none set.
    out = v.power_cut(0x30, {1: point_of(backend)})
    check("setBackendKey cut by a power loss: no outcome, and still no key",
          out == ("none",) and v.call(0x31) == err(NO_BACKEND_KEY), out)
    other = ec.generate_private_key(ec.SECP256R1())
    check("setBackendKey", v.call(0x30, {1: point_of(other)}) == ("ok", None))
    check("setBackendKey again replaces the key", v.call(0x30, {1: point_of(backend)}) == ("ok", None))

    out = v.power_cut(0x31)
    check("lock cut by a power loss: still provisioning", out == ("none",) and v.ok(0x01)[2] is False, out)
    check("lock", v.call(0x31) == ("ok", None))
    check("getInfo after the lock: locked", v.ok(0x01)[2] is True)
    check("makeCsr after the lock is Locked", v.call(0x03, {1: "x"}) == err(LOCKED))
    check("setBackendKey after the lock is Locked", v.call(0x30, {1: point_of(other)}) == err(LOCKED))
    check("lock after the lock is Locked", v.call(0x31) == err(LOCKED))
    check("getPublicKey after the lock: the same key", v.ok(0x02)[1] == point)
    return device, point

# ------------------------------------------------------------------ identity and signing
def signing_checks(v, device):
    digest = hashlib.sha256(b"a TLS handshake").digest()
    r = v.ok(0x04, {1: digest})
    check("sign: a DER signature over the digest", verifies(device, r[1], digest, digest=True))
    check("sign: a 31-byte digest is Malformed", v.call(0x04, {1: digest[:31]}) == err(MALFORMED))
    check("sign: a 33-byte digest is Malformed", v.call(0x04, {1: digest + b"\0"}) == err(MALFORMED))
    check("sign: one signature counted", v.ok(0x01)[3] == 1)

    nonce = os.urandom(32)
    r = v.ok(0x05, {1: nonce})
    check("attest: the count signed is the next one", r[2] == 2, r)
    check("attest: signs the label, the nonce and the count",
          verifies(device, r[1], ATTEST_LABEL + nonce + (2).to_bytes(4, "big")))
    check("attest: not a signature over the nonce alone", not verifies(device, r[1], nonce))
    check("attest: a 15-byte nonce is Malformed", v.call(0x05, {1: nonce[:15]}) == err(MALFORMED))
    check("attest: a 65-byte nonce is Malformed", v.call(0x05, {1: os.urandom(65)}) == err(MALFORMED))
    r = v.ok(0x05, {1: os.urandom(64)})
    check("attest: a 64-byte nonce", r[2] == 3)
    out = v.power_cut(0x04, {1: digest})
    check("sign cut by a power loss: the count is unchanged", out == ("none",) and v.ok(0x01)[3] == 3, out)

# ------------------------------------------------------------------ counters
def counter_checks(v):
    check("readCounter: every counter starts at 0", all(v.ok(0x20, {1: n}) == {1: 0} for n in range(8)))
    check("incrementCounter", v.ok(0x21, {1: 3}) == {1: 1} and v.ok(0x21, {1: 3}) == {1: 2})
    check("the other counters are unchanged", v.ok(0x20, {1: 2}) == {1: 0} and v.ok(0x20, {1: 4}) == {1: 0})
    check("raiseCounter", v.ok(0x22, {1: 3, 2: 1000}) == {1: 1000} and v.ok(0x20, {1: 3}) == {1: 1000})
    check("raiseCounter to the same value is NotHigher", v.call(0x22, {1: 3, 2: 1000}) == err(NOT_HIGHER))
    check("raiseCounter to a lower value is NotHigher", v.call(0x22, {1: 3, 2: 5}) == err(NOT_HIGHER))
    check("counter 8 is BadCounter", v.call(0x20, {1: 8}) == err(BAD_COUNTER))
    check("a counter number that is text is Malformed", v.call(0x20, {1: "3"}) == err(MALFORMED))
    check("raiseCounter to the top", v.ok(0x22, {1: 7, 2: 0xFFFFFFFF}) == {1: 0xFFFFFFFF})
    check("incrementCounter at the top is CounterExhausted", v.call(0x21, {1: 7}) == err(EXHAUSTED))
    out = v.power_cut(0x21, {1: 3})
    check("incrementCounter cut by a power loss: the old value", out == ("none",) and v.ok(0x20, {1: 3}) == {1: 1000}, out)
    out = v.power_cut(0x22, {1: 3, 2: 2000})
    check("raiseCounter cut by a power loss: the old value", out == ("none",) and v.ok(0x20, {1: 3}) == {1: 1000}, out)

# ------------------------------------------------------------------ sealing
def seal_checks(v):
    secret = b"wifi password: correct horse battery staple"
    blob = v.ok(0x10, {1: secret, 2: 3})[1]
    check("seal: the blob is a header, a nonce, the ciphertext and a tag", len(blob) == 6 + 12 + len(secret) + 16)
    check("seal: the header is the format, the counter and its value",
          blob[:6] == bytes([1, 3]) + (1000).to_bytes(4, "big"), blob[:6].hex())
    check("seal: the data is not in the blob", secret not in blob)
    check("unseal", v.ok(0x11, {1: blob}) == {1: secret})
    again = v.ok(0x10, {1: secret, 2: 3})[1]
    check("seal twice: a fresh nonce each time", again[6:18] != blob[6:18])
    empty = v.ok(0x10, {1: b"", 2: 0})[1]
    check("seal and unseal empty data", len(empty) == 34 and v.ok(0x11, {1: empty}) == {1: b""})
    big = os.urandom(1024)
    big_blob = v.ok(0x10, {1: big, 2: 0})[1]
    check("seal and unseal 1024 bytes", v.ok(0x11, {1: big_blob}) == {1: big})
    check("seal: 1025 bytes is Malformed", v.call(0x10, {1: big + b"x", 2: 0}) == err(MALFORMED))
    check("seal: counter 8 is BadCounter", v.call(0x10, {1: secret, 2: 8}) == err(BAD_COUNTER))
    check("seal: no counter is Malformed", v.call(0x10, {1: secret}) == err(MALFORMED))

    tampered = []
    for at in (0, 1, 2, 5, 6, 17, 18, len(blob) - 17, len(blob) - 1):
        changed = blob[:at] + bytes([blob[at] ^ 0x01]) + blob[at + 1:]
        if v.call(0x11, {1: changed}) != err(BAD_BLOB): tampered.append(at)
    check("unseal: a change to any part of the blob is BadBlob", not tampered, tampered)
    check("unseal: a blob cut short is BadBlob", v.call(0x11, {1: blob[:-1]}) == err(BAD_BLOB))
    check("unseal: a blob shorter than 34 bytes is Malformed", v.call(0x11, {1: blob[:33]}) == err(MALFORMED))
    forged = bytes([1, 4]) + blob[2:]
    check("unseal: a blob moved to another counter is BadBlob", v.call(0x11, {1: forged}) == err(BAD_BLOB))
    check("unseal: a format byte of 2 is BadBlob", v.call(0x11, {1: bytes([2]) + blob[1:]}) == err(BAD_BLOB))

    v.ok(0x21, {1: 3})
    check("unseal after the counter rises: RolledBack", v.call(0x11, {1: blob}) == err(ROLLED_BACK))
    fresh = v.ok(0x10, {1: secret, 2: 3})[1]
    check("a blob sealed at the new value opens", v.ok(0x11, {1: fresh}) == {1: secret})
    check("a blob on another counter still opens", v.ok(0x11, {1: empty}) == {1: b""})
    check("unseal into a response too small is ResponseTooSmall", v.call(0x11, {1: fresh}, capacity=40) == err(TOO_SMALL))

# ------------------------------------------------------------------ signed commands
def command_checks(v, backend, point):
    payload = b'{"action": "rotate-key", "slot": 2}'
    r = v.call(0x32, signed_command(backend, point, 1, payload))
    check("verifyCommand: a valid command answers the payload's digest",
          r == ("ok", {1: hashlib.sha256(payload).digest()}), r)
    check("verifyCommand: replayed is Replayed", v.call(0x32, signed_command(backend, point, 1, payload)) == err(REPLAYED))
    check("verifyCommand: sequence 7", v.call(0x32, signed_command(backend, point, 7, payload))[0] == "ok")
    check("verifyCommand: a lower sequence is Replayed",
          v.call(0x32, signed_command(backend, point, 5, payload)) == err(REPLAYED))
    wrong = signed_command(backend, point, 8, payload); wrong[1] = payload + b" "
    check("verifyCommand: another payload is BadSignature", v.call(0x32, wrong) == err(BAD_SIGNATURE))
    wrong = signed_command(backend, point, 8, payload); wrong[2] = 9
    check("verifyCommand: another sequence is BadSignature", v.call(0x32, wrong) == err(BAD_SIGNATURE))
    intruder = ec.generate_private_key(ec.SECP256R1())
    check("verifyCommand: signed by another key is BadSignature",
          v.call(0x32, signed_command(intruder, point, 8, payload)) == err(BAD_SIGNATURE))
    other_device = point_of(ec.generate_private_key(ec.SECP256R1()))
    check("verifyCommand: signed for another device is BadSignature",
          v.call(0x32, signed_command(backend, other_device, 8, payload)) == err(BAD_SIGNATURE))
    good = signed_command(backend, point, 8, payload)
    while len(good[3]) > 71:                           # room for one more byte within the 72 a signature may have
        good = signed_command(backend, point, 8, payload)
    r_, s_ = decode_dss_signature(good[3])
    padded = dict(good); padded[3] = good[3][:1] + bytes([good[3][1] + 1]) + good[3][2:] + b"\0"
    check("verifyCommand: a DER signature with trailing bytes is BadSignature", v.call(0x32, padded) == err(BAD_SIGNATURE))
    raw = dict(good); raw[3] = r_.to_bytes(32, "big") + s_.to_bytes(32, "big")
    check("verifyCommand: a raw r || s signature is BadSignature", v.call(0x32, raw) == err(BAD_SIGNATURE))
    check("verifyCommand: a 73-byte signature is Malformed", v.call(0x32, {**good, 3: good[3] + bytes(73 - len(good[3]))}) == err(MALFORMED))
    # A signature whose r or s is short (a leading zero byte dropped by DER) still verifies.
    while True:
        small = signed_command(backend, point, 8, payload)
        r_, s_ = decode_dss_signature(small[3])
        if r_ < 1 << 248 or s_ < 1 << 248: break
    check("verifyCommand: a DER integer shorter than 32 bytes", v.call(0x32, small)[0] == "ok")
    check("verifyCommand: an empty payload", v.call(0x32, signed_command(backend, point, 9, b""))[0] == "ok")
    out = v.power_cut(0x32, signed_command(backend, point, 10, payload))
    check("verifyCommand cut by a power loss: the sequence is not used up",
          out == ("none",) and v.call(0x32, signed_command(backend, point, 10, payload))[0] == "ok", out)

# ------------------------------------------------------------------ malformed requests
def malformed_checks(v):
    check("an empty request is Malformed", v.card.command([], 256) == ("err", "app", MALFORMED))
    check("an unknown command is UnsupportedCommand", v.call(0x7F) == err(UNSUPPORTED))
    check("a request that is not a map is Malformed", v.call(0x20, raw=enc(3)) == err(MALFORMED))
    check("a truncated map is Malformed", v.call(0x20, raw=bytes([0xA1, 0x01])) == err(MALFORMED))
    check("trailing bytes after the map are Malformed", v.call(0x20, raw=enc({1: 0}) + b"\0") == err(MALFORMED))
    check("an unknown key is Malformed", v.call(0x20, {1: 0, 2: 0}) == err(MALFORMED))
    check("a repeated key is Malformed", v.call(0x20, raw=bytes([0xA2, 0x01, 0x00, 0x01, 0x00])) == err(MALFORMED))
    check("a text key is Malformed", v.call(0x20, raw=bytes([0xA1, 0x61, 0x61, 0x00])) == err(MALFORMED))
    check("a map with a key for getInfo is Malformed", v.call(0x01, {1: 0}) == err(MALFORMED))
    check("getInfo with an empty map", v.call(0x01, {})[0] == "ok")
    check("a key above 3 is Malformed", v.call(0x32, {9: 0}) == err(MALFORMED))

def main():
    backend = ec.generate_private_key(ec.SECP256R1())
    v = Vault()
    device, point = provisioning_checks(v, backend)
    signing_checks(v, device)
    counter_checks(v)
    seal_checks(v)
    command_checks(v, backend, point)
    malformed_checks(v)
    v.card.session_end(); v.card.session_start()
    check("state survives a power cycle", v.ok(0x20, {1: 3}) == {1: 1001} and v.ok(0x01)[2] is True)
    print("ALL PASS" if all(results) else "FAILURES")
    return all(results)

if __name__ == "__main__":
    sys.exit(0 if main() else 1)
