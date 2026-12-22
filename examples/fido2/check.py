"""Independent check of the FIDO2 example applet.

Builds examples/fido2 with the full checker and the ISO 7816 binding check (BP-50a, BP-52), runs a scripted CTAP
session through the reference interpreter, and checks every response with code of its own: a CBOR codec, a DER
parser, and ECDSA verification from src/cardlang/platform/testcrypto.py. None of the applet's logic is reused.

Usage: uv run python -I examples/fido2/check.py . [--backend NAME]      (default: interp, the reference interpreter)
"""
import sys, pathlib, hashlib, hmac
from cardlang import layout
from cardlang.harness import scenario
BACKEND, ARGS = scenario.take_backend(sys.argv[1:])
ROOT = pathlib.Path(ARGS[0]).resolve() if ARGS else layout.at().root
from cardlang.front.lexcheck import lex
from cardlang.harness import backends
from cardlang.platform import p256, testcrypto
from cardlang.front import grammar

# ------------------------------------------------------------------ a small, independent CBOR codec
def enc(v):
    def head(major, n):
        if n < 24: return bytes([major << 5 | n])
        for ai, size in ((24, 1), (25, 2), (26, 4), (27, 8)):
            if n < 1 << (8 * size): return bytes([major << 5 | ai]) + n.to_bytes(size, "big")
    if v is False: return b"\xf4"
    if v is True: return b"\xf5"
    if isinstance(v, int): return head(0, v) if v >= 0 else head(1, -1 - v)
    if isinstance(v, bytes): return head(2, len(v)) + v
    if isinstance(v, str): return head(3, len(v.encode())) + v.encode()
    if isinstance(v, list): return head(4, len(v)) + b"".join(enc(x) for x in v)
    if isinstance(v, dict):
        items = sorted((enc(k), enc(x)) for k, x in v.items())          # canonical: bytewise key order
        return head(5, len(items)) + b"".join(k + x for k, x in items)
    raise TypeError(v)

def dec(b, i=0):
    """(value, next offset). Raises on anything CTAP does not use."""
    ib = b[i]; major, ai = ib >> 5, ib & 31; i += 1
    if major == 7:
        return {20: False, 21: True, 22: None}[ai], i
    if ai < 24: n = ai
    else:
        size = 1 << (ai - 24); n = int.from_bytes(b[i:i + size], "big"); i += size
    if major == 0: return n, i
    if major == 1: return -1 - n, i
    if major == 2: return bytes(b[i:i + n]), i + n
    if major == 3: return bytes(b[i:i + n]).decode(), i + n
    if major == 4:
        out = []
        for _ in range(n): x, i = dec(b, i); out.append(x)
        return out, i
    if major == 5:
        out = {}
        for _ in range(n):
            k, i = dec(b, i); x, i = dec(b, i); out[k] = x
        return out, i
    raise ValueError(f"major type {major}")

def der_to_raw(sig):
    assert sig[0] == 0x30 and sig[1] == len(sig) - 2, "DER SEQUENCE"
    out, i = [], 2
    for _ in range(2):
        assert sig[i] == 0x02; n = sig[i + 1]; v = sig[i + 2:i + 2 + n]
        assert n >= 1 and not (n > 1 and v[0] == 0 and v[1] < 0x80) and v[0] < 0x80, "minimal DER INTEGER"
        out.append(int.from_bytes(v, "big")); i += 2 + n
    assert i == len(sig)
    return list(out[0].to_bytes(32, "big") + out[1].to_bytes(32, "big"))

# ------------------------------------------------------------------ the session
class Session:
    def __init__(self):
        d = layout.at(ROOT).examples / "fido2"
        from cardlang.front import project; files = project.program_files(d)
        g = grammar.load_grammar()
        for f in files:
            assert g.recognize(lex(f.read_bytes()))[0], f"{f.name} does not derive from Annex A"
        self.card = backends.build(BACKEND, files, "iso7816")
        self.card.install(); self.card.session_start()
    def ctap(self, code, params=None):
        data = bytes([code]) + (enc(params) if params is not None else b"")
        out = self.card.command(list(b"\x80\x10\x00\x00" + data), 1280)
        assert out[0] == "ok", f"expected 9000, got {out}"
        return out[1][0], (dec(bytes(out[1]), 1)[0] if len(out[1]) > 1 else None)
    def apdu(self, raw):
        return scenario.status_word(self.card.command(list(raw), 1280))

# ------------------------------------------------------------------ the platform side of the PIN protocols
class PinHost:
    """CTAP 2.1 §6.5.6 and §6.5.7, written independently of the applet."""
    def __init__(self, session, protocol):
        self.s, self.protocol = session, protocol
        self.d = 0x1234567890ABCDEF1234567890ABCDEF1234567890ABCDEF1234567890ABCDEF % p256.N
    def agree(self):
        st, out = self.s.ctap(0x06, {1: self.protocol, 2: 2})
        assert st == 0, f"getKeyAgreement: {st:#x}"
        key = out[1]; peer = (int.from_bytes(key[-2], "big"), int.from_bytes(key[-3], "big"))
        assert key[1] == 2 and key[3] == -25 and key[-1] == 1 and p256.on_curve(peer), key
        z = p256.mul(self.d, peer)[0].to_bytes(32, "big")
        if self.protocol == 1:
            self.secret = hashlib.sha256(z).digest()
        else:
            salt = bytes(32)
            self.secret = bytes(testcrypto.hkdf_sha256(z, salt, b"CTAP2 HMAC key", 32) + testcrypto.hkdf_sha256(z, salt, b"CTAP2 AES key", 32))
        q = p256.mul(self.d)
        self.cose = {1: 2, 3: -25, -1: 1, -2: q[0].to_bytes(32, "big"), -3: q[1].to_bytes(32, "big")}
        return key
    def encrypt(self, data):
        if self.protocol == 1: return bytes(testcrypto.aes_cbc(self.secret, bytes(16), data))
        iv = hashlib.sha256(b"iv" + data).digest()[:16]
        return iv + bytes(testcrypto.aes_cbc(self.secret[32:], iv, data))
    def decrypt(self, data):
        if self.protocol == 1: return bytes(testcrypto.aes_cbc(self.secret, bytes(16), data, decrypt=True))
        return bytes(testcrypto.aes_cbc(self.secret[32:], data[:16], data[16:], decrypt=True))
    def authenticate(self, key, message):
        mac = hmac.new(key[:32], message, hashlib.sha256).digest()
        return mac[:16] if self.protocol == 1 else mac
    def set_pin(self, pin):
        self.agree(); enc = self.encrypt(pin.encode().ljust(64, b"\0"))
        return self.s.ctap(0x06, {1: self.protocol, 2: 3, 3: self.cose, 4: self.authenticate(self.secret, enc), 5: enc})[0]
    def change_pin(self, old, new):
        self.agree(); new_enc = self.encrypt(new.encode().ljust(64, b"\0"))
        hash_enc = self.encrypt(hashlib.sha256(old.encode()).digest()[:16])
        return self.s.ctap(0x06, {1: self.protocol, 2: 4, 3: self.cose, 4: self.authenticate(self.secret, new_enc + hash_enc),
                                  5: new_enc, 6: hash_enc})[0]
    def get_token(self, pin):
        self.agree(); hash_enc = self.encrypt(hashlib.sha256(pin.encode()).digest()[:16])
        st, out = self.s.ctap(0x06, {1: self.protocol, 2: 5, 3: self.cose, 6: hash_enc})
        return st, (self.decrypt(out[2]) if st == 0 else None)
    def retries(self):
        st, out = self.s.ctap(0x06, {1: self.protocol, 2: 1})
        return out[3] if st == 0 else None

def pin_checks(protocol, make_credential, assertion):
    s = Session(); h = PinHost(s, protocol); tag = f"protocol {protocol}: "
    mc, rp, cdh = make_credential
    check(tag + "PIN retries before a PIN is set: 8", h.retries() == 8)
    st, _ = s.ctap(0x01, mc)
    check(tag + "makeCredential without a PIN: allowed", st == 0, hex(st))
    check(tag + "setPIN", h.set_pin("1234") == 0)
    st, info = s.ctap(0x04)
    check(tag + "getInfo: clientPin true after setPIN", info[4]["clientPin"] is True, str(info[4]))
    check(tag + "setPIN again: PIN auth invalid (0x33)", h.set_pin("9999") == 0x33)
    st, _ = s.ctap(0x01, mc)
    check(tag + "makeCredential without a token: token required (0x36)", st == 0x36, hex(st))
    st, token = h.get_token("1234")
    check(tag + "getPinToken: a 32-byte token", st == 0 and len(token) == 32, f"{st:#x}")
    if st != 0:
        return                                   # the rest of the session depends on the token
    st, att = s.ctap(0x01, {**mc, 8: h.authenticate(token, cdh), 9: protocol})
    ok = st == 0 and att[2][32] == 0x45
    check(tag + "makeCredential with the token: UP, UV and AT set (0x45)", ok, f"{st:#x}")
    if ok:
        cred = att[2][55:104]; cose, _ = dec(att[2], 104)
        q = (int.from_bytes(cose[-2], "big"), int.from_bytes(cose[-3], "big"))
        cdh2 = hashlib.sha256(b"pin assertion").digest()
        st, ga = s.ctap(0x02, {1: rp, 2: cdh2, 3: [{"id": cred, "type": "public-key"}], 6: h.authenticate(token, cdh2), 7: protocol})
        valid = st == 0 and ga[2][32] == 0x05 and testcrypto.ecdsa_verify(q, ga[2] + cdh2, der_to_raw(ga[3]))
        check(tag + "getAssertion with the token: UV set, signature verifies", valid, f"{st:#x}")
        st, _ = s.ctap(0x02, {1: rp, 2: cdh2, 3: [{"id": cred, "type": "public-key"}], 6: bytes(len(token) // (2 if protocol == 1 else 1)), 7: protocol})
        check(tag + "getAssertion with a wrong pinUvAuthParam: 0x33", st == 0x33, hex(st))
        st, att3 = s.ctap(0x01, {**mc, 6: {"credProtect": 3}, 8: h.authenticate(token, cdh), 9: protocol})
        cred3 = att3[2][55:104] if st == 0 else b""
        allow3 = [{"id": cred3, "type": "public-key"}]
        st1, _ = s.ctap(0x02, {1: rp, 2: cdh2, 3: allow3})
        st2, _ = s.ctap(0x02, {1: rp, 2: cdh2, 3: allow3, 6: h.authenticate(token, cdh2), 7: protocol})
        check(tag + "credProtect 3: no credential without the PIN (0x2E), an assertion with it",
              st == 0 and st1 == 0x2E and st2 == 0, f"{st:#x} {st1:#x} {st2:#x}")
    st, _ = h.get_token("0000")
    check(tag + "wrong PIN: PIN invalid (0x31), retries 7", st == 0x31 and h.retries() == 7, hex(st))
    h.get_token("0000"); st, _ = h.get_token("0000")
    check(tag + "third consecutive wrong PIN: PIN auth blocked (0x34)", st == 0x34, hex(st))
    st, _ = h.get_token("1234")
    check(tag + "blocked until a power cycle, even with the right PIN", st == 0x34, hex(st))
    s.card.reset(); s.card.session_start()
    st, token = h.get_token("1234")
    check(tag + "after a power cycle: the right PIN works, retries back to 8", st == 0 and h.retries() == 8, hex(st))
    check(tag + "changePIN", h.change_pin("1234", "567890") == 0)
    st, _ = h.get_token("1234")
    st2, _ = h.get_token("567890")
    check(tag + "after changePIN: the old PIN fails, the new one works", st == 0x31 and st2 == 0, f"{st:#x} {st2:#x}")
    for i in range(8):
        if i and i % 3 == 0:
            s.card.reset(); s.card.session_start()
        st, _ = h.get_token("0000")
    check(tag + "eight wrong PINs: PIN blocked (0x32)", st == 0x32 and h.retries() == 0, f"{st:#x} {h.retries()}")
    s.card.reset(); s.card.session_start()
    st, _ = h.get_token("567890")
    check(tag + "PIN blocked survives a power cycle", st == 0x32, hex(st))
    st, _ = s.ctap(0x07)
    st2, info = s.ctap(0x04)
    check(tag + "reset clears the PIN", st == 0 and info[4]["clientPin"] is False and h.retries() == 8, str(info[4]))

results = []
def cred_protect_checks(s, mc, rp, cdh):
    """The credProtect extension (CTAP 2.1 §12.1), for non-resident credentials, without user verification."""
    def assertion(cred_id):
        return s.ctap(0x02, {1: rp, 2: cdh, 3: [{"id": cred_id, "type": "public-key"}]})[0]
    creds = {}
    for level in (1, 2, 3):
        st, att = s.ctap(0x01, {**mc, 6: {"credProtect": level}})
        a = att[2] if st == 0 else b"\0" * 200
        _, cose_end = dec(a, 104) if st == 0 else (None, 0)
        ext, end = dec(a, cose_end) if st == 0 else (None, 0)
        ok = st == 0 and a[32] & 0x80 and a[87] == level and ext == {"credProtect": level} and end == len(a)
        check(f"credProtect {level}: ED set, the extension in authData, the level in the ID", ok, repr(att)[:160])
        creds[level] = a[55:104]
    check("credProtect 1 and 2: an assertion without user verification",
          assertion(creds[1]) == 0 and assertion(creds[2]) == 0)
    check("credProtect 3: no credential without user verification (0x2E)", assertion(creds[3]) == 0x2E)
    st, _ = s.ctap(0x01, {**mc, 5: [{"id": creds[3], "type": "public-key"}]})
    check("credProtect 3: not excluded without user verification", st == 0, hex(st))
    changed = creds[3][:32] + b"\x01" + creds[3][33:]
    check("credProtect 3: a level changed in the ID is not a credential (0x2E)", assertion(changed) == 0x2E)
    st, _ = s.ctap(0x01, {**mc, 6: {"credProtect": 4}})
    check("credProtect 4: invalid option (0x2C)", st == 0x2C, hex(st))
    st, _ = s.ctap(0x01, {**mc, 6: {"credProtect": "3"}})
    check("credProtect as text: unexpected type (0x11)", st == 0x11, hex(st))
    st, att = s.ctap(0x01, {**mc, 6: {"largeBlobKey": True}})
    check("an unknown extension is ignored: no ED flag", st == 0 and not att[2][32] & 0x80, hex(st))
    hmac_secret_registration_checks(s, mc)


def hmac_secret_registration_checks(s, mc):
    """makeCredential with the hmac-secret extension (CTAP 2.1 §12.5)."""
    def extensions(params):
        st, att = s.ctap(0x01, {**mc, 6: params})
        if st != 0:
            return st, None, b""
        a = att[2]; _, end = dec(a, 104)
        return st, (dec(a, end)[0] if a[32] & 0x80 else None), a[end:]
    st, ext, _ = extensions({"hmac-secret": True})
    check("hmac-secret: ED set, {\"hmac-secret\": true} in authData", st == 0 and ext == {"hmac-secret": True}, f"{st:#x} {ext}")
    st, ext, raw = extensions({"hmac-secret": True, "credProtect": 2})
    ok = st == 0 and ext == {"credProtect": 2, "hmac-secret": True} and raw.find(b"credProtect") < raw.find(b"hmac-secret")
    check("hmac-secret with credProtect: both, credProtect first (canonical order)", ok, f"{st:#x} {ext}")
    st, ext, _ = extensions({"hmac-secret": False})
    check("hmac-secret false: not asked for, no extensions", st == 0 and ext is None, f"{st:#x} {ext}")
    st, _, _ = extensions({"hmac-secret": 1})
    check("hmac-secret not a Boolean: unexpected type (0x11)", st == 0x11, hex(st))


def hmac_secret_checks(mc, protocol):
    """getAssertion with the hmac-secret extension (CTAP 2.1 §12.5), with one PIN/UV auth protocol."""
    tag = f"hmac-secret, protocol {protocol}: "
    s = Session(); h = PinHost(s, protocol)
    rp, cdh = mc[2]["id"], hashlib.sha256(b"hmac-secret assertion").digest()
    made = []
    for user, extensions in ((b"h1", {"hmac-secret": True}), (b"h2", {"hmac-secret": True}), (b"h3", None)):
        params = {**mc, 3: {"id": user, "name": "u"}, 7: {"rk": True}}
        if extensions: params[6] = extensions
        st, att = s.ctap(0x01, params)
        cose, _ = dec(att[2], 104)
        made.append((att[2][55:104], (int.from_bytes(cose[-2], "big"), int.from_bytes(cose[-3], "big"))))
    salt1, salt2 = hashlib.sha256(b"salt one").digest(), hashlib.sha256(b"salt two").digest()
    def ask(cred, salts, change=None, params=None, allow=True):
        h.agree()
        enc = h.encrypt(salts)
        given = {1: h.cose, 2: enc, 3: h.authenticate(h.secret, enc)}
        if protocol == 2: given[4] = 2
        if change: change(given)
        request = {1: rp, 2: cdh, 4: {"hmac-secret": given}, **(params or {})}
        if allow: request[3] = [{"id": cred, "type": "public-key"}]
        st, ga = s.ctap(0x02, request)
        if st != 0: return st, None, None
        a = ga[2]
        ext = dec(a, 37)[0] if a[32] & 0x80 else {}
        return st, (h.decrypt(ext["hmac-secret"]) if "hmac-secret" in ext else None), ga
    (c1, q1), (c2, _), (c3, _) = made
    st, one, ga = ask(c1, salt1)
    valid = st == 0 and testcrypto.ecdsa_verify(q1, ga[2] + cdh, der_to_raw(ga[3]))
    check(tag + "one salt: ED, a 32-byte output, and the signature over the longer authData verifies",
          valid and one is not None and len(one) == 32, f"{st:#x}")
    check(tag + "the same salt again: the same output", ask(c1, salt1)[1] == one)
    st, two, _ = ask(c1, salt1 + salt2)
    check(tag + "two salts: 64 bytes, the first output the same", st == 0 and two is not None and len(two) == 64 and two[:32] == one, f"{st:#x}")
    check(tag + "another salt: another output", two is not None and two[32:] != one)
    check(tag + "another credential: another output", ask(c2, salt1)[1] not in (None, one))
    check(tag + "a credential made without the extension has a CredRandom too", ask(c3, salt1)[1] not in (None, one))
    st, first, ga = ask(None, salt1, allow=False)
    users, outputs = [ga[4]["id"] if st == 0 else None], [first]
    for _ in range(2):
        st, ga = s.ctap(0x08)
        ext = dec(ga[2], 37)[0] if st == 0 and ga[2][32] & 0x80 else {}
        users.append(ga[4]["id"] if st == 0 else None)
        outputs.append(h.decrypt(ext["hmac-secret"]) if "hmac-secret" in ext else None)
    want = [ask(c, salt1)[1] for c in (c3, c2, c1)]      # after the list: any other command ends it
    check(tag + "without an allowList, then getNextAssertion: each credential's own output, newest first",
          users == [b"h3", b"h2", b"h1"] and outputs == want and None not in want, f"{users}")
    h.set_pin("1234"); st, token = h.get_token("1234")
    st, verified, ga = ask(c1, salt1, params={6: h.authenticate(token, cdh), 7: protocol})
    check(tag + "with the PIN: UV, and CredRandomWithUV's output, not the one without",
          st == 0 and ga[2][32] & 0x04 and verified not in (None, one), f"{st:#x}")
    check(tag + "up false: unsupported option (0x2B)", ask(c1, salt1, params={5: {"up": False}})[0] == 0x2B)
    def wrong_auth(given): given[3] = bytes(len(given[3]))
    check(tag + "a wrong saltAuth: PIN auth invalid (0x33)", ask(c1, salt1, wrong_auth)[0] == 0x33)
    check(tag + "48 bytes of salts: invalid parameter (0x02)", ask(c1, salt1 + salt2[:16])[0] == 0x02)
    def no_auth(given): del given[3]
    check(tag + "no saltAuth: missing parameter (0x14)", ask(c1, salt1, no_auth)[0] == 0x14)
    st, _ = s.ctap(0x02, {1: rp, 2: cdh, 3: [{"id": c1, "type": "public-key"}], 4: {"hmac-secret": 5}})
    check(tag + "an input that isn't a map: unexpected type (0x11)", st == 0x11, hex(st))


def resident_checks(mc):
    """Discoverable credentials (CTAP 2.1 §6.1.2): keeping them, a full store, power cycles and reset."""
    s = Session()
    def make(user_id):
        return s.ctap(0x01, {**mc, 3: {"id": user_id, "name": "user"}, 7: {"rk": True}})[0]
    check("rk: a discoverable credential is made", make(b"\x01") == 0)
    check("rk: a user ID of 65 bytes: invalid length (0x03)", make(bytes(65)) == 0x03)
    statuses = [make(bytes([i])) for i in range(2, 17)]
    check("rk: 16 discoverable credentials fit", all(st == 0 for st in statuses), str(statuses))
    check("rk: a 17th: key store full (0x28)", make(b"\x11") == 0x28)
    check("rk: the same RP and user again replaces its own credential", make(b"\x05") == 0)
    st, _ = s.ctap(0x01, mc)
    check("rk: a non-resident credential is made when the store is full", st == 0, hex(st))
    s.card.reset(); s.card.session_start()
    check("rk: the store is still full after a power cycle", make(b"\x12") == 0x28)
    st, _ = s.ctap(0x07)
    check("rk: authenticatorReset empties the store", st == 0 and make(b"\x12") == 0, hex(st))


def discoverable_checks(mc):
    """getAssertion without an allowList, and getNextAssertion (CTAP 2.1 §6.2, §6.3), without user verification."""
    s = Session()
    rp, cdh = mc[2]["id"], hashlib.sha256(b"discoverable").digest()
    def make(user_id, rp_entity=mc[2], extra=None):
        st, att = s.ctap(0x01, {**mc, 2: rp_entity, 3: {"id": user_id, "name": "user"}, 7: {"rk": True}, **(extra or {})})
        if st != 0:
            return st, None, None
        cose, _ = dec(att[2], 104)
        return st, att[2][55:104], (int.from_bytes(cose[-2], "big"), int.from_bytes(cose[-3], "big"))
    def discover(params=None):
        return s.ctap(0x02, {1: rp, 2: cdh, **(params or {})})
    st, _ = discover()
    check("discoverable: none for the RP: no credentials (0x2E)", st == 0x2E, hex(st))
    keys = {}
    for user in (b"u1", b"u2", b"u3"):
        st, cred, q = make(user)
        keys[user] = (cred, q)
    make(b"u9", {"id": "other.example"})
    s.ctap(0x01, mc)
    st, ga = discover()
    first = ga if st == 0 else {}
    cred, q = keys[b"u3"]
    ad = first.get(2, b"")
    valid = st == 0 and first.get(1) == {"id": cred, "type": "public-key"} and len(ad) == 37 and testcrypto.ecdsa_verify(q, ad + cdh, der_to_raw(first[3]))
    check("discoverable: the newest first, its signature verifies", valid, repr(ga)[:200])
    check("discoverable: the user ID only, and 3 credentials", first.get(4) == {"id": b"u3"} and first.get(5) == 3, repr(ga)[:200])
    counts = [int.from_bytes(ad[33:37], "big")] if st == 0 else []
    users = []
    for _ in range(2):
        st, ga = s.ctap(0x08)
        if st == 0:
            cred, q = keys[ga[4]["id"]]
            ok = ga[1]["id"] == cred and 5 not in ga and testcrypto.ecdsa_verify(q, ga[2] + cdh, der_to_raw(ga[3]))
            users.append(ga[4]["id"] if ok else None)
            counts.append(int.from_bytes(ga[2][33:37], "big"))
    check("getNextAssertion: the older two, newest first, without the count; signatures verify", users == [b"u2", b"u1"], str(users))
    check("getNextAssertion: the counter increases", counts == sorted(set(counts)) and len(counts) == 3, str(counts))
    st, _ = s.ctap(0x08)
    check("getNextAssertion after the last: not allowed (0x30)", st == 0x30, hex(st))
    discover(); s.ctap(0x04)
    st, _ = s.ctap(0x08)
    check("getNextAssertion after another command: not allowed (0x30)", st == 0x30, hex(st))
    discover(); s.card.reset(); s.card.session_start()
    st, _ = s.ctap(0x08)
    check("getNextAssertion after a power cycle: not allowed (0x30)", st == 0x30, hex(st))
    make(b"u2")
    st, ga = discover()
    check("discoverable: an account made again is the newest", st == 0 and ga[4] == {"id": b"u2"} and ga[5] == 3, repr(ga)[:160])
    make(b"u5", extra={6: {"credProtect": 2}}); make(b"u6", extra={6: {"credProtect": 3}})
    st, ga = discover()
    check("discoverable: credProtect 2 and 3 not listed without user verification", st == 0 and ga[5] == 3 and ga[4]["id"] == b"u2", repr(ga)[:160])
    st, _ = discover({3: [{"id": keys[b"u1"][0], "type": "public-key"}]})
    st2, _ = s.ctap(0x08)
    check("getAssertion with an allowList keeps no list (0x30 next)", st == 0 and st2 == 0x30, f"{st:#x} {st2:#x}")


def discoverable_uv_checks(mc):
    """Discoverable credentials with the PIN: names cut to 64 bytes, given only for more than one account."""
    s = Session(); h = PinHost(s, 2)
    h.set_pin("1234"); st, token = h.get_token("1234")
    rp, cdh = mc[2]["id"], hashlib.sha256(b"discoverable uv").digest()
    def make(user, rp_entity=mc[2], extra=None):
        c = hashlib.sha256(user["id"]).digest()
        return s.ctap(0x01, {**mc, 1: c, 2: rp_entity, 3: user, 7: {"rk": True}, 8: h.authenticate(token, c), 9: 2, **(extra or {})})[0]
    def discover(rp_id):
        return s.ctap(0x02, {1: rp_id, 2: cdh, 6: h.authenticate(token, cdh), 7: 2})
    long_name, cut_display = "n" * 70, "a" * 63 + "éé"
    made = [make({"id": b"v1", "name": "short"}),
            make({"id": b"v2", "name": long_name, "displayName": cut_display}, extra={6: {"credProtect": 3}})]
    st, ga = discover(rp)
    ok = made == [0, 0] and st == 0 and ga[2][32] == 0x05 and ga[5] == 2
    check("discoverable with the PIN: UV set, credProtect 3 listed, 2 credentials", ok, f"{made} {st:#x} {repr(ga)[:160]}")
    user = ga[4] if st == 0 else {}
    check("discoverable with the PIN: name cut to 64 bytes, displayName cut before a split character",
          user == {"id": b"v2", "name": "n" * 64, "displayName": "a" * 63}, repr(user))
    st, ga = s.ctap(0x08)
    check("getNextAssertion with the PIN: a user without displayName has none", st == 0 and ga[4] == {"id": b"v1", "name": "short"}, repr(ga)[:160])
    make({"id": b"w1", "name": "solo"}, {"id": "solo.example"})
    st, ga = discover("solo.example")
    check("discoverable with the PIN, one account: the user ID only, no count", st == 0 and ga[4] == {"id": b"w1"} and 5 not in ga, repr(ga)[:160])


def check(name, cond, detail=""):
    results.append(cond); print(("PASS " if cond else "FAIL ") + name + ("" if cond else " | " + detail))

def main():
    s = Session()
    sel = s.card.select()
    check("SELECT returns FIDO_2_0", sel == ("ok", list(b"FIDO_2_0")), str(sel))

    st, info = s.ctap(0x04)
    check("getInfo", st == 0 and info[1] == ["FIDO_2_0"] and info[2] == ["credProtect", "hmac-secret"]
          and info[3] == b"CardLangExample1"
          and info[4] == {"rk": True, "up": True, "plat": False, "clientPin": False} and info[5] == 1280
          and info[6] == [2, 1], str(info))

    rp, cdh = "webauthn.io", hashlib.sha256(b"client data").digest()
    mc = {1: cdh, 2: {"id": rp, "name": "WebAuthn.io"}, 3: {"id": b"\x01", "name": "alice"},
          4: [{"alg": -257, "type": "public-key"}, {"alg": -7, "type": "public-key"}]}
    st, att = s.ctap(0x01, mc)
    ok = st == 0 and att[1] == "packed" and set(att[3]) == {"alg", "sig"} and att[3]["alg"] == -7
    a = att[2] if ok else b""
    ok = ok and a[:32] == hashlib.sha256(rp.encode()).digest() and a[32] == 0x41 and a[37:53] == b"CardLangExample1"
    cred_len = int.from_bytes(a[53:55], "big") if ok else 0
    cred = a[55:55 + cred_len]
    cose, end = dec(a, 55 + cred_len) if ok else ({}, 0)
    ok = ok and cred_len == 49 and end == len(a) and cose.get(1) == 2 and cose.get(3) == -7 and cose.get(-1) == 1
    q = (int.from_bytes(cose[-2], "big"), int.from_bytes(cose[-3], "big")) if ok else None
    check("makeCredential: packed attestation, authData, COSE key on the curve", ok and p256.on_curve(q), repr(att)[:200])
    self_signed = ok and testcrypto.ecdsa_verify(q, a + cdh, der_to_raw(att[3]["sig"]))
    check("makeCredential: the self-attestation verifies with the credential's own key", self_signed, repr(att)[:200])
    first_count = int.from_bytes(a[33:37], "big") if ok else -1

    def assertion(rp_id, cred_id, client_hash):
        return s.ctap(0x02, {1: rp_id, 2: client_hash, 3: [{"id": cred_id, "type": "public-key"}]})
    for i in (1, 2):
        cdh2 = hashlib.sha256(b"assertion %d" % i).digest()
        st, ga = assertion(rp, cred, cdh2)
        ad = ga[2] if st == 0 else b""
        ok = st == 0 and ga[1] == {"id": cred, "type": "public-key"} and len(ad) == 37 and ad[:32] == a[:32] and ad[32] == 0x01
        count = int.from_bytes(ad[33:37], "big") if ok else -1
        valid = ok and testcrypto.ecdsa_verify(q, ad + cdh2, der_to_raw(ga[3]))
        check(f"getAssertion {i}: DER signature verifies with the credential's COSE key", valid, repr(ga)[:200])
        check(f"getAssertion {i}: counter increases", count == first_count + i, f"{count}")

    st, _ = assertion("evil.example", cred, cdh)
    check("getAssertion for another RP: no credentials (0x2E)", st == 0x2E, hex(st))
    tampered = cred[:-1] + bytes([cred[-1] ^ 1])
    st, _ = assertion(rp, tampered, cdh)
    check("getAssertion with a tampered credential ID: no credentials (0x2E)", st == 0x2E, hex(st))
    st, _ = s.ctap(0x01, {**mc, 5: [{"id": cred, "type": "public-key"}]})
    check("makeCredential with the credential in excludeList: 0x19", st == 0x19, hex(st))
    st, _ = s.ctap(0x01, {**mc, 4: [{"alg": -257, "type": "public-key"}]})
    check("makeCredential without ES256: unsupported algorithm (0x26)", st == 0x26, hex(st))
    st, _ = s.ctap(0x01, {**mc, 7: {"rk": True}})
    check("makeCredential with rk: a discoverable credential", st == 0, hex(st))
    st, _ = s.ctap(0x01, {1: cdh})
    check("makeCredential without rp: missing parameter (0x14)", st == 0x14, hex(st))
    # Fields of the wrong type, or required ones missing: missing parameter (0x14) or unexpected
    # type (0x11), as FIDO's conformance tests expect.
    user = {"id": b"\x01", "name": "alice"}
    allow = [{"id": cred, "type": "public-key"}]
    malformed = [
        ("makeCredential: extensions not a map", 0x01, {**mc, 6: []}, 0x11),
        ("makeCredential: rp.name not text", 0x01, {**mc, 2: {"id": rp, "name": 1}}, 0x11),
        ("makeCredential: rp.icon not text", 0x01, {**mc, 2: {"id": rp, "icon": b"x"}}, 0x11),
        ("makeCredential: user.id missing", 0x01, {**mc, 3: {"name": "alice"}}, 0x14),
        ("makeCredential: user.id not bytes", 0x01, {**mc, 3: {"id": "alice"}}, 0x11),
        ("makeCredential: user.name not text", 0x01, {**mc, 3: {**user, "name": 1}}, 0x11),
        ("makeCredential: user.displayName not text", 0x01, {**mc, 3: {**user, "displayName": 1}}, 0x11),
        ("makeCredential: user.icon not text", 0x01, {**mc, 3: {**user, "icon": b"x"}}, 0x11),
        ("makeCredential: pubKeyCredParams entry without alg", 0x01, {**mc, 4: [{"type": "public-key"}]}, 0x14),
        ("makeCredential: pubKeyCredParams alg not an integer", 0x01,
         {**mc, 4: [{"alg": "-7", "type": "public-key"}]}, 0x11),
        ("makeCredential: excludeList entry without type", 0x01, {**mc, 5: [{"id": cred}]}, 0x14),
        ("makeCredential: excludeList entry without id", 0x01, {**mc, 5: [{"type": "public-key"}]}, 0x14),
        ("makeCredential: excludeList id not bytes", 0x01, {**mc, 5: [{"id": "x", "type": "public-key"}]}, 0x11),
        ("getAssertion: allowList entry without type", 0x02, {1: rp, 2: cdh, 3: [{"id": cred}]}, 0x14),
        ("getAssertion: allowList entry without id", 0x02, {1: rp, 2: cdh, 3: [{"type": "public-key"}]}, 0x14),
        ("getAssertion: allowList id not bytes", 0x02, {1: rp, 2: cdh, 3: [{"id": "x", "type": "public-key"}]}, 0x11),
        ("getAssertion: extensions not a map", 0x02, {1: rp, 2: cdh, 3: allow, 4: []}, 0x11),
    ]
    for name, code, params, want in malformed:
        st, _ = s.ctap(code, params)
        check(f"{name}: {want:#04x}", st == want, hex(st))
    st, _ = s.ctap(0x02, {1: rp, 2: cdh, 3: [{"id": cred, "type": "other"}, *allow]})
    check("getAssertion: an allowList entry of an unknown type is skipped", st == 0, hex(st))
    cred_protect_checks(s, mc, rp, cdh)
    out = s.card.command(list(b"\x80\x10\x00\x00\x01" + bytes.fromhex("a1011805")), 1280)
    check("non-canonical CBOR: invalid CBOR (0x12)", out[0] == "ok" and out[1] == [0x12], str(out))
    st, _ = s.ctap(0x99)
    check("unknown CTAP command: invalid command (0x01)", st == 0x01, hex(st))
    check("unknown INS: status word 6D00", s.apdu(b"\x80\x20\x00\x00") == 0x6D00)
    check("short APDU: status word 6700", s.apdu(b"\x80") == 0x6700)

    st, _ = s.ctap(0x07)
    check("reset", st == 0, hex(st))
    st, _ = assertion(rp, cred, cdh)
    check("after reset, the old credential is unknown (0x2E)", st == 0x2E, hex(st))
    st, att = s.ctap(0x01, mc)
    check("after reset, the counter starts again at 0", st == 0 and att[2][33:37] == b"\0\0\0\0", repr(att)[:120])

    s.card.reset(); s.card.session_start()
    st, att2 = s.ctap(0x01, mc)
    cred2 = att2[2][55:104]
    st2, _ = assertion(rp, cred2, cdh)
    check("after a security reset, credentials still work (persistent HMAC keys)", st == 0 and st2 == 0, f"{st} {st2}")

    # These start cards of their own, and a board is one card at a time: the first isn't used after.
    resident_checks(mc)
    discoverable_checks(mc)
    discoverable_uv_checks(mc)
    hmac_secret_checks(mc, 1)
    hmac_secret_checks(mc, 2)
    for protocol in (2, 1):
        pin_checks(protocol, (mc, rp, cdh), assertion)
    print("ALL PASS" if all(results) else "FAILURES")

if __name__ == "__main__":
    main()
