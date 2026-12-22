#!/usr/bin/env python3
"""Drives xivimed the way xivime.ime does and checks what comes back.

Run it through scripts/fcitx-sandbox.sh so it talks to a private fcitx5 + Mozc:

    scripts/fcitx-sandbox.sh python3 tests/daemon_test.py build/xivimed
"""
import os
import socket
import struct
import subprocess
import sys
import time

HELLO, KEY, FOCUS, RESET, SELECT, SET_OPEN, STATE, WELCOME = 1, 2, 3, 4, 5, 6, 0x80, 0x81
PROTO_VERSION = 1
ZENKAKU_HANKAKU, HENKAN, MUHENKAN, RETURN, ESCAPE = 0xFF2A, 0xFF23, 0xFF22, 0xFF0D, 0xFF1B


class State:
    def __init__(self, payload):
        self.pos = 0
        self.data = payload
        self.handled = bool(self.u8())
        self.open = bool(self.u8())
        self.commit = self.string()
        self.segments = [(self.u32(), self.string()) for _ in range(self.u16())]
        self.cursor = self.i32()
        self.selected = self.i32()
        self.candidates = [(self.string(), self.string()) for _ in range(self.u16())]
        assert self.pos == len(payload), "trailing bytes in XM_STATE"

    @property
    def preedit(self):
        return "".join(text for _, text in self.segments)

    def take(self, fmt):
        value = struct.unpack_from(fmt, self.data, self.pos)[0]
        self.pos += struct.calcsize(fmt)
        return value

    def u8(self): return self.take("<B")
    def u16(self): return self.take("<H")
    def u32(self): return self.take("<I")
    def i32(self): return self.take("<i")

    def string(self):
        length = self.u16()
        text = self.data[self.pos:self.pos + length].decode("utf-8")
        self.pos += length
        return text


class Client:
    def __init__(self, port, token):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=3)
        self.seq = 0
        self.slowest = 0.0
        self.token = token

    def request(self, kind, payload=b"", expect=STATE):
        self.seq += 1
        body = struct.pack("<BI", kind, self.seq) + payload
        start = time.perf_counter()
        self.sock.sendall(struct.pack("<I", len(body)) + body)
        length = struct.unpack("<I", self.read(4))[0]
        reply = self.read(length)
        self.slowest = max(self.slowest, time.perf_counter() - start)
        kind, seq = struct.unpack_from("<BI", reply)
        assert kind == expect and seq == self.seq, "unexpected reply"
        return State(reply[5:]) if kind == STATE else reply[5:]

    def read(self, count):
        data = b""
        while len(data) < count:
            chunk = self.sock.recv(count - len(data))
            if not chunk:
                raise ConnectionError("daemon closed the connection")
            data += chunk
        return data

    def hello(self, version=PROTO_VERSION):
        return self.request(HELLO, self.token.encode() + struct.pack("<II", os.getpid(), version), WELCOME)

    def key(self, keysym, keycode=0, mods=0):
        return self.request(KEY, struct.pack("<IIIB", keysym, keycode, mods, 0))

    def type(self, text):
        state = None
        for char in text:
            state = self.key(ord(char))
        return state


failures = 0


def check(what, ok, detail=""):
    global failures
    print(("ok   " if ok else "FAIL ") + what + ("" if ok else "  " + detail))
    failures += not ok


def main():
    daemon = subprocess.Popen([sys.argv[1], "--verbose"])
    endpoint = os.path.join(os.environ["XDG_RUNTIME_DIR"], "xivime", "endpoint")
    try:
        for _ in range(50):
            if os.path.exists(endpoint):
                break
            time.sleep(0.1)
        port, token, daemon_token = open(endpoint).read().split()
        check("endpoint file is private", os.stat(endpoint).st_mode & 0o077 == 0)

        intruder = Client(int(port), "0" * 32)
        try:
            intruder.hello()
            check("a wrong token is rejected", False)
        except (ConnectionError, OSError):
            check("a wrong token is rejected", True)

        early = Client(int(port), token)
        try:
            early.key(ord("a"))
            check("a request before the hello is rejected", False)
        except (ConnectionError, OSError):
            check("a request before the hello is rejected", True)

        other = Client(int(port), token)
        other.hello(PROTO_VERSION + 1)
        try:
            other.key(ord("a"))
            check("an IME of another protocol version is turned away", False)
        except (ConnectionError, OSError):
            check("an IME of another protocol version is turned away", True)

        # connections that never say hello must not keep the real client out
        idle = [socket.create_connection(("127.0.0.1", int(port)), timeout=3) for _ in range(8)]

        c = Client(int(port), token)
        welcome = c.hello()
        check("the daemon proves that it wrote the endpoint file", welcome[:32] == daemon_token.encode())
        check("and states its protocol version", struct.unpack("<I", welcome[32:])[0] == PROTO_VERSION)
        for sock in idle:
            sock.close()
        s = c.request(FOCUS, b"\1")
        check("starts with the input method inactive", not s.open)

        s = c.key(ord("a"))
        check("inactive: keys are not handled", not s.handled and not s.preedit and not s.commit)

        s = c.key(HENKAN)
        check("Henkan activates Mozc", s.handled and s.open)
        c.slowest = 0.0  # the first activation starts Mozc's conversion server

        s = c.type("nihongo")
        check("typing builds the composition", s.handled and s.preedit == "にほんご", repr(s.preedit))
        check("cursor is at the end", s.cursor == len("にほんご".encode()), str(s.cursor))

        s = c.key(ord(" "))
        check("Space converts", s.preedit == "日本語", repr(s.preedit))
        check("converted segment is highlighted", bool(s.segments) and bool(s.segments[0][0] & 0x10))

        s = c.key(ord(" "))
        words = [text for _, text in s.candidates]
        check("second Space opens the candidate list", len(words) >= 3 and s.selected == 1, repr((s.selected, words)))
        check("candidate descriptions are stripped", words[:2] == ["日本語", "ニホンゴ"], repr(words[:3]))

        s = c.request(SELECT, struct.pack("<i", 0))
        check("picking a candidate puts it in the composition", s.preedit == "日本語" and not s.commit, repr(s.preedit))
        s = c.key(RETURN)
        check("Enter commits the conversion", s.commit == "日本語" and not s.preedit and not s.candidates, repr(s.commit))

        s = c.type("kyou")
        s = c.key(RETURN)
        check("Enter commits the composition", s.handled and s.commit == "きょう" and not s.preedit, repr(s.commit))
        s = c.key(RETURN)
        check("Enter with no composition is not handled", not s.handled and not s.commit)

        c.type("abc")
        s = c.request(RESET)
        check("reset drops the composition", not s.preedit and not s.commit and not s.candidates)
        s = c.type("ka")
        check("composition restarts cleanly after a reset", s.preedit == "か", repr(s.preedit))
        s = c.key(ESCAPE)
        check("Escape cancels", s.handled and not s.preedit)

        s = c.key(MUHENKAN)
        check("Muhenkan deactivates", not s.open)
        s = c.key(ZENKAKU_HANKAKU)
        check("Hankaku/Zenkaku toggles on", s.handled and s.open)
        s = c.request(SET_OPEN, b"\0")
        check("the application can close the input method", not s.open)
        s = c.request(SET_OPEN, b"\1")
        check("the application can open the input method", s.open)

        check("round trips stay under 20 ms", c.slowest < 0.020, "%.1f ms" % (c.slowest * 1000))
        print("slowest round trip: %.2f ms" % (c.slowest * 1000))
    finally:
        daemon.terminate()
        daemon.wait(timeout=5)
    check("endpoint file is removed on exit", not os.path.exists(endpoint))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
