"""The C VM's native library against the Python VM's, on random calls, run by tests/run_checks.py.

The C VM's native library, vm/c/src/natives.c and the files it names, is a port of the Python VM's
src/cardlang/pyvm/natives.py, check for check. A small program (testdata/natives/program.card) makes any card.* call of
the Base Profile from the bytes of a request: which call, the identifiers, the enums, the lengths of up to three inputs,
the output's capacity, and whether the views are in persistent storage. Random sessions of such calls run on both VMs,
and every answer must be the same: the payload, the output's bytes, or the error.

The data is chosen so that many calls succeed: keys of the right sizes, and signatures, ciphertexts and public keys from
earlier answers. Identifiers are small, so that keys and operations meet in the one identifier space (PLT-20). The same
numbers come every time.

Usage: uv run python -I tests/natives_check.py . --backend cvm [--sessions N]
"""
import argparse
import random
import sys

from cardlang import layout
from cardlang.harness import backends

INPUTS_STORED, OUTPUT_STORED = 1, 2
KEYS = (1, 2, 3, 4, 21)
ONE_SHOT = (5, 6, 7, 8, 9, 10, 11, 12, 35, 36, 37, 38)
OPERATIONS = (13, 14, 15, 16, 17, 18, 19, 20)
CODECS = (22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34)
LENGTHS = (0, 1, 12, 15, 16, 17, 31, 32, 33, 48, 64, 65, 70)
CAPACITIES = (0, 1, 15, 16, 31, 32, 33, 63, 64, 65, 80, 300)
MAX_INPUT = 250

# Each session starts with these keys: an identifier, a KeyType ordinal and a KeyStorage ordinal.
AES, EC, HMAC = 1, 2, 3
START_KEYS = ((AES, 0, 0), (EC, 2, 0), (HMAC, 4, 1))
# The key that a call needs.
KEY_OF = {2: AES, 3: EC, 6: HMAC, 7: EC, 8: EC, 9: EC, 11: AES, 12: AES, 14: HMAC, 15: EC, 16: EC, 35: EC, 36: EC, 37: AES,
          38: AES}
SIGN, VERIFY, SIGN_DIGEST, VERIFY_DIGEST, ENCRYPT_AEAD, DECRYPT_AEAD = 7, 8, 35, 36, 37, 38
BEGIN_DIGEST, BEGIN_MAC, BEGIN_SIGN, BEGIN_VERIFY, UPDATE, FINISH, FINISH_VERIFY = 13, 14, 15, 16, 17, 18, 19

# For half of the calls, the sizes that the call needs: the inputs' lengths, and the output's capacity.
FITTING = {
    2: ((32,), 0), 3: ((), 65), 5: ((40,), 32), 6: ((40,), 32), 7: ((40,), 64), 8: ((40, 64), 0), 9: ((65,), 32),
    10: ((32, 16, 8), 300), 11: ((16, 32), 32), 12: ((16, 32), 32), 18: ((), 64), 19: ((64,), 0), 21: ((), 32),
    35: ((32,), 64), 36: ((32, 64), 0), 37: ((12, 8, 20), 36), 38: ((12, 8, 36), 20),
}


def request(call, flags=0, first_id=0, second_id=0, ordinal=0, other=0, inputs=(), capacity=0, number=0):
    inputs = [bytes(i)[:MAX_INPUT] for i in inputs] + [b""] * (3 - len(inputs))
    header = [call, flags, first_id, second_id, ordinal, other, *(len(i) for i in inputs[:3]), capacity >> 8, capacity & 0xFF,
              (number >> 16) & 0xFF, (number >> 8) & 0xFF, number & 0xFF]
    return list(bytes(header) + b"".join(inputs[:3]))


class Session:
    """Random calls, with the answers kept as data for later calls."""

    def __init__(self, rng):
        self.rng = rng
        self.produced = [b"\x00" * 32]
        self.signed = {}                            # by the call that signed: the last message, and its signature
        self.last = None
        self.queue = []                             # the rest of an operation's run

    def start(self):
        """The requests that make the session's keys."""
        return [request(1, 0, key, 0, kind, storage) for key, kind, storage in START_KEYS]

    def data(self):
        rng = self.rng
        kind = rng.randrange(6)
        if kind <= 1 and self.produced:
            data = rng.choice(self.produced)
        elif kind == 2:
            data = bytes([rng.choice((0x02, 0x30, 0x5F, 0x9F, 0xBF, 0x1F, 0x81, 0xA1))]) + rng.randbytes(rng.randrange(8))
        else:
            data = rng.randbytes(rng.choice(LENGTHS))
        if rng.random() < 0.15 and data:
            data = data[:-1] if rng.random() < 0.5 else data + b"\x00"
        return data

    def operation_run(self):
        """A whole multi-part operation: begin, updates and the end, then a new one with the same identifier."""
        rng = self.rng
        op, life = rng.randrange(6), rng.choice((0, 1, 1, 1))
        begin, key = rng.choice(((BEGIN_DIGEST, 0), (BEGIN_MAC, HMAC), (BEGIN_SIGN, EC), (BEGIN_VERIFY, EC)))
        message, signature = self.signed.get(SIGN, (self.sized(40), self.sized(64)))
        run = [(begin, op, key, life, (), 0)]
        if rng.random() < 0.8:
            run.append((UPDATE, op, 0, 0, (message,), 0))
        if begin == BEGIN_VERIFY:
            run.append((FINISH_VERIFY, op, 0, 0, (signature,), 0))
        else:
            run.append((FINISH, op, 0, 0, (), rng.choice((32, 64, 16))))
        again = rng.choice((BEGIN_DIGEST, BEGIN_MAC, BEGIN_SIGN, BEGIN_VERIFY))
        run.append((again, op, {BEGIN_MAC: HMAC, BEGIN_DIGEST: 0}.get(again, EC), life, (), 0))
        return [(call, request(call, 0, first, second, ordinal, 0, inputs=inputs, capacity=capacity), list(inputs))
                for call, first, second, ordinal, inputs, capacity in run]

    def next_request(self):
        rng = self.rng
        if not self.queue and rng.random() < 0.06:
            self.queue = self.operation_run()
        if self.queue:
            call, sent, inputs = self.queue.pop(0)
            self.last = (call, inputs)
            return sent
        call = rng.choice(KEYS * 2 + ONE_SHOT + OPERATIONS * 2 + CODECS)
        flags = rng.choice((0, 0, 0, INPUTS_STORED, OUTPUT_STORED, INPUTS_STORED | OUTPUT_STORED))
        ids = (rng.randrange(6), rng.randrange(6))
        ordinals = (rng.randrange(6), rng.randrange(4))
        number = rng.choice((0, 1, 16, 32, 255, 300, 8160, 8161, rng.randrange(1 << 24)))
        inputs = [self.data() for _ in range(3)]
        capacity = rng.choice(CAPACITIES)
        if call in FITTING and rng.random() < 0.5:
            lengths, capacity = FITTING[call]
            inputs = [self.sized(n) for n in lengths]
            number = rng.choice((32, number))
            if call in KEY_OF:
                ids = (KEY_OF[call], ids[1]) if call not in OPERATIONS else (ids[0], KEY_OF[call])
            signer = {VERIFY: SIGN, VERIFY_DIGEST: SIGN_DIGEST, DECRYPT_AEAD: ENCRYPT_AEAD}.get(call)
            if signer in self.signed:
                inputs = list(self.signed[signer])
        self.last = (call, inputs)
        return request(call, flags, *ids, *ordinals, inputs=inputs, capacity=capacity, number=number)

    def sized(self, length):
        """Data of a length: from an earlier answer if there is one of that length."""
        same = [d for d in self.produced if len(d) == length]
        if same and self.rng.random() < 0.7:
            return self.rng.choice(same)
        if length == 65:
            return bytes([4]) + self.rng.randbytes(64)
        return self.rng.randbytes(length)

    def keep(self, outcome):
        call, inputs = self.last
        if outcome[0] == "ok" and call in (SIGN, SIGN_DIGEST):
            self.signed[call] = (inputs[0], bytes(outcome[1][4:68]))
        if outcome[0] == "ok" and call == ENCRYPT_AEAD:
            self.signed[call] = (inputs[0], inputs[1], bytes(outcome[1][4:]))
        if outcome[0] == "ok" and len(outcome[1]) > 4:
            output = bytes(outcome[1][4:])
            for size in (12, 16, 32, 64, 65):
                if len(output) >= size and self.rng.random() < 0.3:
                    self.produced.append(output[:size])
            self.produced = self.produced[-40:]


def main():
    ap = argparse.ArgumentParser(description="Compare the C VM's native library with the Python VM's.")
    ap.add_argument("root", help="the repository root, as run_checks passes it")
    ap.add_argument("--backend", default="cvm")
    ap.add_argument("--sessions", type=int, default=40)
    ap.add_argument("--calls", type=int, default=150)
    args = ap.parse_args()
    program = [layout.at(args.root).tests / "testdata" / "natives" / "program.card"]
    rng = random.Random(1)
    outcomes, wrong, calls = {}, [], 0
    for number in range(args.sessions):
        cards = [backends.build(name, program) for name in ("pyvm", args.backend)]
        for card in cards:
            card.seed(b"natives %d" % number)
            card.install()
            card.session_start()
        session = Session(rng)
        for sent in session.start():
            for card in cards:
                card.command(sent, 400)
        for _ in range(args.calls):
            if rng.random() < 0.03:
                for card in cards:
                    card.session_start()
            sent = session.next_request()
            answers = [card.command(sent, 400) for card in cards]
            calls += 1
            kind = answers[0][0] if answers[0][0] != "err" else answers[0][2]
            outcomes[sent[0], kind] = outcomes.get((sent[0], kind), 0) + 1
            if answers[0] != answers[1] and len(wrong) < 5:
                wrong.append(f"session {number}, {bytes(sent).hex()}: the Python VM {answers[0]}, {args.backend} {answers[1]}")
            session.keep(answers[0])
    succeeded = {call for call, kind in outcomes if kind == "ok"}
    never = sorted(set(KEYS + ONE_SHOT + OPERATIONS + CODECS) - succeeded)
    ok = not wrong
    print("PASS" if ok else "FAIL", f"{calls} calls agree, the same payload, output or error", "| " + "; ".join(wrong) if wrong else "")
    errors = sorted({kind for _, kind in outcomes if kind != "ok"})
    print("PASS", f"errors seen: {', '.join(map(str, errors))}; calls that never succeeded: {never or 'none'}")
    print("ALL PASS" if ok else "FAILURES")
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
