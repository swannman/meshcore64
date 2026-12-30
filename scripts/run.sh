#!/bin/bash
# Launch tcpser + VICE for testing meshcore64.
#
# Prerequisites:
#   brew install vice tcpser
#
# Usage: make run        (builds the program and disk image first)
#
# The companion address is entered inside the program (first launch, or F2)
# and saved on the disk image, so it survives rebuilds.

set -e

TCPSER_PORT=25232
PRG="build/meshcore64.prg"
D64="build/meshcore64.d64"

if [ ! -f "$PRG" ] || [ ! -f "$D64" ]; then
    echo "Build first: make d64"
    exit 1
fi

# tcpser bridges the emulated modem's AT commands to TCP.
# -v: port for VICE's ip232 protocol, -s: baud rate, -l: log level
echo "Starting tcpser on port $TCPSER_PORT..."
tcpser -v "$TCPSER_PORT" -s 9600 -l 4 &
TCPSER_PID=$!
trap 'kill "$TCPSER_PID" 2>/dev/null || true' EXIT
sleep 1

# SwiftLink at $DE00 with NMI interrupts (the program's receive path needs
# NMI), attached to tcpser over ip232. All settings are given explicitly so
# this works with a fresh VICE configuration.
echo "Starting VICE with SwiftLink..."
x64sc \
    -acia1 -acia1base 56832 -acia1mode 1 -acia1irq 1 \
    -myaciadev 2 \
    -rsdev3 "127.0.0.1:$TCPSER_PORT" -rsdev3baud 9600 -rsdev3ip232 \
    -8 "$D64" \
    -autostart "$PRG"

echo "Done."
