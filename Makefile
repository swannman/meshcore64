CC = cl65
AS = ca65
CFLAGS = -t c64 -O --standard c99
ASFLAGS = -t c64
LDFLAGS = -t c64 -m build/meshcore64.map

TARGET = build/meshcore64.prg
D64 = build/meshcore64.d64
C_SOURCES = src/main.c src/screen.c src/serial.c src/meshcore.c src/input.c \
            src/config.c src/charset.c
S_SOURCES = src/nmi_acia.s
C_OBJECTS = $(C_SOURCES:src/%.c=build/%.o)
S_OBJECTS = $(S_SOURCES:src/%.s=build/%.o)
OBJECTS = $(C_OBJECTS) $(S_OBJECTS)
HEADERS = $(wildcard src/*.h)

# Host-side protocol tests (plain C compiler, no cc65 needed)
HOSTCC ?= cc
TEST_BIN = build/test_meshcore
TEST_SOURCES = tests/test_meshcore.c src/meshcore.c src/charset.c

.PHONY: all clean run vice d64 test

all: $(TARGET)

$(TARGET): $(OBJECTS) | build
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS)

build/%.o: src/%.c $(HEADERS) | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/%.o: src/%.s | build
	$(AS) $(ASFLAGS) -o $@ $<

build:
	mkdir -p build

# Disk image with the program on it. Rebuilding replaces the program but
# keeps anything else on an existing image (e.g. the saved config).
d64: $(D64)

$(D64): $(TARGET)
	[ -f $@ ] || c1541 -format "meshcore,mc" d64 $@
	-c1541 -attach $@ -delete meshcore64 >/dev/null 2>&1
	c1541 -attach $@ -write $(TARGET) meshcore64

test: $(TEST_BIN)
	$(TEST_BIN)

$(TEST_BIN): $(TEST_SOURCES) $(HEADERS) | build
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -g -Isrc -o $@ $(TEST_SOURCES)

clean:
	rm -rf build

# Build, then launch tcpser + VICE with SwiftLink emulation
run: $(D64)
	./scripts/run.sh

# VICE only, without a modem bridge
vice: $(TARGET)
	x64sc -autostart $(TARGET)
