#!/usr/bin/env python3
"""Stands in for xivimed as a program that merely sits on the port named in
the endpoint file: it answers the hello, but cannot prove that it wrote the
file. The IME must then not send it anything. Reports on stderr."""
import os
import socket
import struct
import sys

server = socket.socket()
server.bind(("127.0.0.1", 0))
server.listen(8)
directory = os.path.join(os.environ["XDG_RUNTIME_DIR"], "xivime")
os.makedirs(directory, mode=0o700, exist_ok=True)
with open(os.open(os.path.join(directory, "endpoint"), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "w") as file:
    file.write("%d %s %s\n" % (server.getsockname()[1], "a" * 32, "b" * 32))

while True:
    conn, _ = server.accept()
    conn.settimeout(5)
    try:
        hello = conn.recv(4096)
        if len(hello) < 9:
            continue
        print("impostor: hello received", file=sys.stderr)
        seq = struct.unpack_from("<I", hello, 5)[0]
        conn.sendall(struct.pack("<IBI", 5 + 32 + 4, 0x81, seq) + b"0" * 32 + struct.pack("<I", 1))
        if conn.recv(4096):
            print("impostor: the IME kept talking", file=sys.stderr)
    except OSError:
        pass
    finally:
        conn.close()
