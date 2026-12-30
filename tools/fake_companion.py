#!/usr/bin/env python3
"""A stand-in MeshCore companion radio for testing MeshCore64 without hardware.

Listens on a TCP port and speaks enough of the companion protocol for the
client to connect, list channels and contacts, and exchange messages:

  * channel messages you send are echoed back by a bot a moment later
  * direct messages are acknowledged (except to the contact "Silent") and
    answered
  * lines typed on stdin are delivered as channel messages, e.g.
        Alice: hello from the terminal
    or, to a specific channel / as a DM from a contact:
        #1 Alice: hello
        @Bob are you there?

Usage: tools/fake_companion.py [--port 5000] [--name NAME] [--contacts N]
                                [--script FILE] [--no-replies] [--verbose]

--script FILE feeds lines from FILE as if typed, each prefixed by a delay in
seconds ("2.5 Alice: hi"), for unattended runs.
"""
import argparse
import socket
import struct
import sys
import threading
import time

FRAME_IN, FRAME_OUT = 0x3C, 0x3E
NODE_NAME = "C64 Test"
CHANNELS = ["Public", "#c64", "#test"]


def key_for(i):
    return bytes([0x10 + i]) * 32


class Companion:
    def __init__(self, conn, args):
        self.conn = conn
        self.args = args
        self.lock = threading.Lock()
        self.queue = []          # frames waiting for SYNC_NEXT_MSG
        self.timers = []
        self.contacts = [("Alice", 1), ("Bob", 1), ("Silent", 1),
                         ("Hilltop Repeater", 2), ("Club Room", 3)]
        for i in range(args.contacts):
            self.contacts.append((f"Extra{i:02d}", 1 if i % 2 == 0 else 2))

    # -- output ------------------------------------------------------------
    def send(self, payload):
        with self.lock:
            try:
                self.conn.sendall(bytes([FRAME_OUT]) + struct.pack("<H", len(payload)) + payload)
            except OSError:
                pass

    def later(self, delay, fn):
        t = threading.Timer(delay, fn)
        t.daemon = True
        t.start()
        self.timers.append(t)

    def enqueue(self, frame):
        self.queue.append(frame)
        self.send(bytes([0x83]))                     # PUSH_MSG_WAITING

    def channel_msg(self, idx, text):
        self.enqueue(bytes([0x11, 0, 0, 0, idx, 0xFF, 0]) +
                     struct.pack("<I", int(time.time())) + text.encode())

    def direct_msg(self, contact_idx, text):
        self.enqueue(bytes([0x10, 0, 0, 0]) + key_for(contact_idx)[:6] + bytes([0xFF, 0]) +
                     struct.pack("<I", int(time.time())) + text.encode())

    # -- commands ----------------------------------------------------------
    def handle(self, cmd):
        code = cmd[0]
        if self.args.verbose:
            print(f"{time.strftime('%H:%M:%S')} cmd 0x{code:02x} ({len(cmd)} bytes)", flush=True)
        if code == 0x01:                             # APP_START
            self.send(bytes([0x05, 1, 20, 22]) + bytes(32) + bytes(8) + bytes(4) +
                      struct.pack("<II", 910525000, 62500) + bytes([7, 5]) + self.args.name.encode())
        elif code == 0x05:                           # GET_DEVICE_TIME
            self.send(bytes([0x09]) + struct.pack("<I", int(time.time())))
        elif code == 0x16:                           # DEVICE_QUERY
            self.send(bytes([0x0D, 10, 50, len(CHANNELS) + 1]) + bytes(8))
        elif code == 0x1F:                           # GET_CHANNEL
            idx = cmd[1]
            name = CHANNELS[idx] if idx < len(CHANNELS) else ""
            self.send(bytes([0x12, idx]) + name.encode().ljust(32, b"\0") + bytes(16))
        elif code == 0x04:                           # GET_CONTACTS
            self.send(bytes([0x02]) + struct.pack("<I", len(self.contacts)))
            for i, (name, ctype) in enumerate(self.contacts):
                self.send(bytes([0x03]) + key_for(i) + bytes([ctype, 0, 0]) + bytes(64) +
                          name.encode().ljust(32, b"\0") +
                          struct.pack("<IiiI", 1700000000 + i, 0, 0, 1700000000 + i))
            self.send(bytes([0x04]) + struct.pack("<I", 1700000000))
        elif code == 0x0A:                           # SYNC_NEXT_MSG
            self.send(self.queue.pop(0) if self.queue else bytes([0x0A]))
        elif code == 0x03:                           # SEND_CHANNEL_TXT_MSG
            idx, text = cmd[2], cmd[7:].decode(errors="replace")
            print(f"[channel {idx}] {self.args.name}: {text}", flush=True)
            if idx < len(CHANNELS):
                self.send(bytes([0x00]))
                if not self.args.no_replies:
                    self.later(1.0, lambda: self.channel_msg(idx, f"EchoBot: you said: {text}"))
            else:
                self.send(bytes([0x01, 2]))          # ERR not found
        elif code == 0x02:                           # SEND_TXT_MSG
            prefix, text = cmd[7:13], cmd[13:].decode(errors="replace")
            who = next((i for i in range(len(self.contacts)) if key_for(i)[:6] == prefix), None)
            if who is None:
                self.send(bytes([0x01, 2]))
                return
            name = self.contacts[who][0]
            print(f"[dm to {name}] {text}", flush=True)
            ack = struct.pack("<I", int(time.time() * 1000) & 0xFFFFFFFF or 1)
            self.send(bytes([0x06, 0]) + ack + struct.pack("<I", 4000))
            if name != "Silent":
                self.later(1.5, lambda: self.send(bytes([0x82]) + ack + struct.pack("<I", 1500)))
                if not self.args.no_replies:
                    self.later(2.5, lambda: self.direct_msg(who, f"got your message: {text}"))
        else:
            self.send(bytes([0x01, 1]))              # ERR unsupported

    # -- operator input ----------------------------------------------------
    def inject(self, line):
        line = line.strip()
        if not line:
            return
        if line.startswith("@"):
            name, _, text = line[1:].partition(" ")
            for i, (cname, _t) in enumerate(self.contacts):
                if cname.lower() == name.lower():
                    self.direct_msg(i, text)
                    return
            # not a known contact: a DM from a stranger
            self.enqueue(bytes([0x10, 0, 0, 0]) + bytes([0xEE, 0x01, 0x02, 0x03, 0x04, 0x05]) +
                         bytes([0xFF, 0]) + struct.pack("<I", int(time.time())) + text.encode())
            return
        idx = 1
        if line.startswith("#") and line[1:2].isdigit():
            idx, line = int(line[1]), line[2:].strip()
        self.channel_msg(idx, line)

    def run_script(self, path):
        for raw in open(path, encoding="utf-8"):
            raw = raw.rstrip("\n")
            if not raw.strip() or raw.startswith(";"):
                continue
            delay, _, line = raw.partition(" ")
            time.sleep(float(delay))
            self.inject(line)

    def serve(self):
        buf = b""
        while True:
            try:
                data = self.conn.recv(1024)
            except OSError:
                break
            if not data:
                break
            buf += data
            while len(buf) >= 3:
                if buf[0] != FRAME_IN:
                    buf = buf[1:]
                    continue
                (length,) = struct.unpack("<H", buf[1:3])
                if len(buf) < 3 + length:
                    break
                cmd, buf = buf[3:3 + length], buf[3 + length:]
                if cmd:
                    self.handle(cmd)
        for t in self.timers:
            t.cancel()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=5000)
    ap.add_argument("--contacts", type=int, default=0, help="extra contacts to add to the list")
    ap.add_argument("--name", default=NODE_NAME, help="node name the radio reports")
    ap.add_argument("--no-replies", action="store_true",
                    help="don't echo channel messages or answer DMs (acks are still sent)")
    ap.add_argument("--verbose", action="store_true", help="log every command received")
    ap.add_argument("--script", help="file of '<delay> <line>' entries to inject after a client connects")
    args = ap.parse_args()

    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", args.port))
    srv.listen(1)
    print(f"fake companion listening on 127.0.0.1:{args.port}", flush=True)

    current = {"c": None}

    def stdin_loop():
        for line in sys.stdin:
            if current["c"]:
                current["c"].inject(line)

    threading.Thread(target=stdin_loop, daemon=True).start()

    while True:
        conn, addr = srv.accept()
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        comp = Companion(conn, args)
        current["c"] = comp
        print(f"client connected from {addr[0]}", flush=True)
        if args.script:
            threading.Thread(target=comp.run_script, args=(args.script,), daemon=True).start()
        comp.serve()
        current["c"] = None
        conn.close()
        print("client disconnected", flush=True)


if __name__ == "__main__":
    main()
