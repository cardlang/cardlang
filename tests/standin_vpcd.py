"""A stand-in for vsmartcard's vpcd, for the checks: it listens like vpcd and speaks its length-prefixed protocol, so
a virtual card's link can be tested without a reader (tests/card_check.py, tests/dap_check.py)."""
import socket
from cardlang.card import vpcd

class StandInVpcd:
    """vpcd's side of the socket: it listens, and speaks the length-prefixed protocol."""
    def __init__(self):
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.bind(("127.0.0.1", 0)); self.server.listen(1)
        self.port = self.server.getsockname()[1]
        self.conn = None
    def accept(self, timeout=60):
        self.server.settimeout(timeout)
        self.conn, _ = self.server.accept(); self.conn.settimeout(60)
    def send(self, data): self.conn.sendall(len(data).to_bytes(2, "big") + bytes(data))
    def receive(self):
        def read(n):
            out = b""
            while len(out) < n:
                chunk = self.conn.recv(n - len(out))
                if not chunk: raise OSError("closed")
                out += chunk
            return out
        return read(int.from_bytes(read(2), "big"))
    def control(self, code): self.send(bytes([code]))
    def atr(self): self.control(vpcd.GET_ATR); return self.receive()
    def apdu(self, raw): self.send(raw); return self.receive()
    def closed(self, timeout=5):
        """Whether the card's side closes the connection within the timeout: the card is out of the reader."""
        self.conn.settimeout(timeout)
        try: self.receive(); return False
        except TimeoutError: return False               # an OSError too: nothing happened
        except OSError: return True
        finally: self.conn.settimeout(60)
    def drop(self): self.conn.close(); self.conn = None
    def close(self):
        if self.conn: self.conn.close()
        self.server.close()
