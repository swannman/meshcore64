#!/usr/bin/env python3
"""Regenerate demo.gif by driving the real program in VICE.

Starts the fake companion, tcpser and VICE (on a throwaway disk image, with
default VICE settings), plays a scripted session through VICE's remote
monitor, and assembles the screenshots into an animated GIF.

Needs: x64sc and c1541 (VICE), tcpser, Python with Pillow. Build first.

Usage: make && tools/make_demo.py [output.gif]
"""
import os
import socket
import subprocess
import sys
import tempfile
import time

from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PRG = os.path.join(ROOT, "build", "meshcore64.prg")
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "demo.gif")
RADIO_PORT, TCPSER_PORT, MONITOR_PORT = 5001, 25232, 6510
SCALE = 2
MAX_STILL_MS = 2000    # longest any unchanged screen is shown

F1, F3, F5, F7, F4, F6, F8 = "\\x85", "\\x86", "\\x87", "\\x88", "\\x8a", "\\x8b", "\\x8c"
UP, RETURN = "\\x91", "\\x0d"

work = tempfile.mkdtemp(prefix="mc64demo")
frames = []          # (PIL image, duration ms)
procs = []


class Monitor:
    """VICE remote text monitor. Emulation stops while a command runs and
    resumes on 'x', so one connection is kept for the whole session."""

    def __init__(self):
        deadline = time.time() + 15
        while True:
            try:
                self.s = socket.create_connection(("127.0.0.1", MONITOR_PORT), timeout=2)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.1)
        self.s.settimeout(0.12)

    def _drain(self):
        try:
            while self.s.recv(4096):
                pass
        except OSError:
            pass

    def cmd(self, text):
        self.s.sendall(text.encode("latin-1") + b"\n")
        self._drain()
        self.s.sendall(b"x\n")
        self._drain()


def shot(ms):
    """Capture the screen as the next frame, shown for ms milliseconds."""
    path = os.path.join(work, "f%04d.png" % len(frames))
    mon.cmd('screenshot "%s" 2' % path)
    for _ in range(40):
        if os.path.exists(path) and os.path.getsize(path) > 0:
            break
        time.sleep(0.05)
    im = Image.open(path).convert("RGB")
    frames.append((im.resize((im.width * SCALE, im.height * SCALE), Image.NEAREST), ms))


def hold(ms):
    """Show the last frame for longer."""
    im, d = frames[-1]
    frames[-1] = (im, d + ms)


def key(k, ms=350, settle=0.35):
    mon.cmd("keybuf " + k)
    time.sleep(settle)
    shot(ms)


def petscii(ch):
    """PETSCII code for an ASCII character (escapes are passed through raw)."""
    c = ord(ch)
    if "a" <= ch <= "z":
        return c - 0x20
    if "A" <= ch <= "Z":
        return c + 0x80
    return c


def type_text(text, ms=70):
    for ch in text:
        key("\\x%02x" % petscii(ch), ms, settle=0.12)


def radio(line):
    """Have the fake radio deliver an incoming message."""
    companion.stdin.write(line + "\n")
    companion.stdin.flush()


def wait(seconds, ms):
    """Let real time pass, then capture."""
    time.sleep(seconds)
    shot(ms)


def start(cmd, **kw):
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, **kw)
    procs.append(p)
    return p


try:
    # Throwaway disk: the program plus a config pointing at the fake radio
    d64 = os.path.join(work, "demo.d64")
    conf = os.path.join(work, "meshconf.txt")
    open(conf, "w").write("127.0.0.1:%d" % RADIO_PORT)
    quiet = dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    subprocess.run(["c1541", "-format", "meshcore,mc", "d64", d64], **quiet)
    subprocess.run(["c1541", "-attach", d64, "-write", PRG, "meshcore64"], **quiet)
    subprocess.run(["c1541", "-attach", d64, "-write", conf, "meshconf,s"], **quiet)

    companion = subprocess.Popen(
        [sys.executable, os.path.join(ROOT, "tools", "fake_companion.py"),
         "--port", str(RADIO_PORT), "--name", "C64", "--no-replies"]
        + (["--verbose"] if os.environ.get("DEMO_DEBUG") else []),
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    procs.append(companion)
    companion.stdout.readline()                      # "listening"
    start(["tcpser", "-v", str(TCPSER_PORT), "-s", "9600", "-l", "0"])
    time.sleep(1)
    start(["x64sc", "-default", "-minimized", "+sound",
           "-acia1", "-acia1base", "56832", "-acia1mode", "1", "-acia1irq", "1",
           "-myaciadev", "2",
           "-rsdev3", "127.0.0.1:%d" % TCPSER_PORT, "-rsdev3baud", "9600", "-rsdev3ip232",
           "-8", d64, "-autostart", PRG,
           "-remotemonitor", "-remotemonitoraddress", "ip4://127.0.0.1:%d" % MONITOR_PORT],
          cwd=work)
    mon = Monitor()

    # Boot, LOAD and the connect sequence: sample until the radio sees us
    import threading
    connected = threading.Event()
    def watch_radio():
        for line in companion.stdout:
            if os.environ.get("DEMO_DEBUG"):
                sys.stderr.write("%.2f radio: %s" % (time.time() - t0, line))
            if line.startswith("client connected"):
                connected.set()
    t0 = time.time()
    threading.Thread(target=watch_radio, daemon=True).start()
    while not connected.is_set():
        if time.time() - t0 > 120:
            sys.exit("the program never connected to the fake radio")
        time.sleep(0.4)
        shot(350)

    # Messages that were waiting on the radio show up right after connecting
    for line in [
        "#1 Alice: morning all, anyone on the mesh yet?",
        "#1 Bob: here. the repeater on the hill is back up, I can hear the whole valley again",
        "#1 Alice: nice! I'm getting three hops out now",
        "#1 Dana: same here, signal reports are welcome",
        "#1 Bob: Dana you are loud and clear, about -6 dB at my end",
        "#1 Alice: I hear someone got a Commodore 64 onto the mesh",
        "#1 Dana: no way. over a SwiftLink?",
        "#1 Bob: yep, 9600 baud of pure nostalgia",
        "#1 Alice: has anyone seen them on yet?",
        "#1 Dana: not yet, but I'm leaving this channel open all day just in case",
    ]:
        radio(line)
    for _ in range(5):
        wait(0.6, 350)
    hold(1200)

    # A mention of us (highlighted) while we watch
    radio("#1 Bob: @[C64] there you are! how is the SwiftLink holding up after all these years?")
    wait(2.0, 2200)

    # Reply with an @-mention; the input line scrolls as the text grows
    key(UP, 500)     # cycles through recent senders: Dana...
    key(UP, 700)     # ...then Bob
    type_text("still going strong, and long messages scroll sideways now")
    hold(700)
    key(RETURN, 1500, settle=0.8)

    # Messages arrive elsewhere: unread marker in the status bar
    radio("@Alice got a minute?")
    radio("#0 Carol: good morning from the Public channel")
    wait(2.5, 2000)

    # Jump to the unread DM and answer; delivery turns the name green
    key(F8, 1300, settle=0.6)
    type_text("sure, what's up")
    key(RETURN, 900, settle=0.6)
    wait(1.6, 1500)
    radio("@Alice just checking delivery receipts work :)")
    wait(2.5, 2200)

    # A contact that never acknowledges: the message goes red
    key(F5, 500, settle=0.5)
    key(F5, 900, settle=0.5)
    type_text("are you there?")
    key(RETURN, 1400, settle=0.6)
    wait(8.0, 2200)

    # Back to the channel and page through the scrollback
    key(F8, 1500, settle=0.6)
    key(F1, 1500, settle=0.6)
    key(F4, 2200, settle=0.6)
    key(F6, 3000, settle=0.6)

    # Drop blank frames from before the machine came up, and don't make
    # the viewer sit through disk loading in real time
    while len(frames) > 1 and len(frames[0][0].getcolors(maxcolors=256) or []) == 1:
        frames.pop(0)
    merged = []
    for im, d in frames:
        if merged and merged[-1][0].tobytes() == im.tobytes():
            merged[-1] = (im, merged[-1][1] + d)
        else:
            merged.append((im, d))
    frames = [(im, min(d, MAX_STILL_MS)) for im, d in merged]

    images = [im.quantize(colors=16, dither=Image.Dither.NONE) for im, _ in frames]
    images[0].save(OUT, save_all=True, append_images=images[1:],
                   duration=[d for _, d in frames], loop=0, optimize=True)
    print("%s: %d frames, %.1f s, %d KB" % (
        OUT, len(frames), sum(d for _, d in frames) / 1000, os.path.getsize(OUT) // 1024))
finally:
    for p in reversed(procs):
        p.terminate()
