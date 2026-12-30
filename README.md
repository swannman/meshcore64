# MeshCore64

A Commodore 64 chat client for [MeshCore](https://github.com/ripplebiz/MeshCore) mesh radio networks. Connects to a MeshCore companion device via a SwiftLink cartridge and lets you send and receive messages over LoRa mesh.

![C64](https://img.shields.io/badge/platform-Commodore%2064-blue)
![License](https://img.shields.io/badge/license-MIT-green)

## Demo

![MeshCore64 Demo](demo.gif)

## Features

- **Channel messaging** &mdash; Send and receive on up to 8 mesh channels
- **Direct messages** &mdash; Private 1:1 conversations, each in its own view, with the 32 most recently heard chat contacts on your radio (repeaters, room servers and sensors are left out). A DM from anyone else opens a conversation named after their key, e.g. `?a1b2c3`
- **Long messages** &mdash; The input line scrolls sideways, so you can type up to the radio's limit (about 150 characters), and received messages are word-wrapped
- **Scrollback** &mdash; Page back through earlier messages in any conversation
- **Unread marker and chime** &mdash; The status bar shows how many other conversations have new messages; one key jumps to the next
- **Delivery status** &mdash; DMs turn from yellow (pending) to green when delivery is acknowledged, or red if no acknowledgement arrives; messages the radio refuses show red straight away
- **@-mention cycling** &mdash; Press Up/Down to cycle through senders in the current channel and auto-insert `@[name]` mentions
- **Persistent config** &mdash; Companion IP:port saved to disk (floppy or SD on device 8) so you only configure once
- **Auto-reconnect** &mdash; Detects connection loss and automatically redials
- **NMI-driven serial** &mdash; Interrupt-driven receive buffer prevents lost bytes during screen updates

## Hardware Requirements

- Commodore 64 (or emulator)
- **SwiftLink** RS-232 cartridge (directly, or via [Ultimate 64](https://ultimate64.com) / [1541 Ultimate](https://1541ultimate.net))
- A MeshCore companion radio reachable over TCP (WiFi companion firmware, which listens on port 5000)
- Optional: floppy drive or SD card on device 8 for config persistence

## Building

Requires the [cc65](https://cc65.github.io/) 6502 C compiler toolchain.

```bash
# Install cc65 (macOS)
brew install cc65

# Build the program: build/meshcore64.prg
make

# ...and a disk image with the program on it: build/meshcore64.d64
# (needs c1541, which comes with VICE)
make d64

# Run the protocol tests on your computer (no cc65 or emulator needed)
make test
```

`make d64` only replaces the program on an existing image, so a saved companion address survives rebuilds.

## Running in VICE (Emulator)

The easiest way to test is with the [VICE](https://vice-emu.sourceforge.io/) emulator and [tcpser](https://github.com/FozzTexx/tcpser) as a TCP-to-modem bridge.

```bash
# Install dependencies (macOS)
brew install vice tcpser

# Build and run (starts tcpser + VICE with SwiftLink emulation)
make run
```

Or manually:

```bash
# 1. Start tcpser (bridges TCP to modem AT commands)
tcpser -v 25232 -s 9600 -l 4 &

# 2. Build the disk image (program + config persistence)
make d64

# 3. Launch VICE with SwiftLink cartridge
x64sc \
    -acia1 -acia1base 56832 -acia1mode 1 -acia1irq 1 \
    -myaciadev 2 \
    -rsdev3 127.0.0.1:25232 -rsdev3baud 9600 -rsdev3ip232 \
    -8 build/meshcore64.d64 \
    -autostart build/meshcore64.prg
```

The SwiftLink must be set to NMI interrupts (`-acia1irq 1`); with IRQ or none, nothing is received.

### Testing without a radio

`tools/fake_companion.py` is a stand-in companion: it serves a few channels and contacts, echoes channel messages back, acknowledges and answers DMs (except to the contact "Silent"), and delivers whatever you type into its terminal as incoming messages.

```bash
tools/fake_companion.py            # listens on 127.0.0.1:5000
make run                           # then enter 127.0.0.1:5000 as the companion address
```

## Running on C64 Ultimate

If you have an [Ultimate 64](https://ultimate64.com) or [1541 Ultimate-II+](https://1541ultimate.net), the built-in SwiftLink emulation can connect directly to your MeshCore companion over your local network — no physical cartridge or tcpser needed.

### One-time setup

In the Ultimate configuration menu (F2 on Ultimate 64, or the cartridge button on Ultimate-II+):

1. Enable **Modem** / ACIA emulation
2. Set **ACIA Base Address** to `$DE00`
3. Set **IRQ Mode** to **NMI**
4. Disable any cartridge or REU emulation that uses the IO1 ($DE00) address space

### Loading the program

Copy `build/meshcore64.d64` to a USB stick or transfer it via FTP to the Ultimate (port 21), then mount the D64 image and:

```
LOAD "MESHCORE64",8,1
RUN
```

On first launch, enter your companion device's IP:port (e.g., `192.168.2.145:5000`). The Ultimate's modem emulation handles the `ATDT` dial command and opens a raw TCP socket to the companion.

## Usage

On first launch you'll see a setup screen to enter your companion device's IP:port (e.g., `192.168.2.145:5000`). This is saved to disk for subsequent launches.

After connecting, the `#c64` channel is shown if your radio has it, otherwise the first channel.

### Keyboard

| Key | Action |
|-----|--------|
| **Return** | Send message |
| **Del** | Backspace |
| **F1 / F3** | Next / previous channel |
| **F5 / F7** | Next / previous DM contact |
| **F4 / F6** | Scroll back to older / forward to newer messages |
| **F8** | Jump to the next conversation with unread messages |
| **Up / Down** | Cycle @-mention target (channels only) |
| **F2** | Settings (edit companion address) |

When other conversations have unread messages, the status bar shows `*N` (the number of such conversations) in yellow. A `<` at the start of the input line means the beginning of a long message has scrolled out of view.

### Message Colors

| Color | Meaning |
|-------|---------|
| Yellow (sender) | Your message, accepted by the radio |
| Green (sender) | Your DM, delivery confirmed |
| Red (sender) | Not sent (radio refused or did not answer), or a DM with no delivery confirmation in the expected time. A late confirmation still turns it green |
| Light blue | @-mention of another user |
| Yellow (text) | @-mention of you |

## Project Structure

```
src/
  main.c        Main loop, UI logic, mention cycling, delivery tracking
  meshcore.c    MeshCore protocol (framing, commands, message parsing)
  serial.c      SwiftLink ACIA driver (modem dialing, polling + NMI modes)
  screen.c      40-column display, message log shared by all conversations
  input.c       Non-blocking keyboard handling
  config.c      Persistent config via CBM file I/O
  nmi_acia.s    NMI interrupt handler for serial receive
  charset.c     PETSCII / ASCII / screen code conversion, word wrap
tests/
  test_meshcore.c     Protocol tests, run on the host against a scripted serial port
tools/
  fake_companion.py   Stand-in companion radio for testing without hardware
scripts/
  run.sh        Launch helper (tcpser + VICE)
```

## Protocol

Communicates with a MeshCore companion device using the companion radio's binary frame protocol (the one [meshcore_py](https://github.com/meshcore-dev/meshcore_py) speaks over TCP). The companion device handles all radio operations; this client sends commands and receives messages over the serial link at 9600 baud.

A radio with a very large contact list takes a while to connect: the whole list has to be read at 9600 baud, roughly one second per six contacts.

## License

MIT &mdash; see [LICENSE](LICENSE).
