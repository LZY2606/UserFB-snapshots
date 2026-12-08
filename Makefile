# Quick local build of the replay tool without CMake.
CC ?= cc
CFLAGS ?= -O2 -std=c99 -Wall -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE
CAPTURE ?= data/gateway_capture.bin

all: telnet-replay

telnet-replay: tools/telnet-replay.c libtelnet.c libtelnet.h
	$(CC) $(CFLAGS) -I. -o $@ tools/telnet-replay.c libtelnet.c

# Feed the same capture whole, in random chunks and byte by byte; every
# digest should agree with the whole-file run for the same flags.
replay: telnet-replay
	@sh tools/replay.sh ./telnet-replay $(CAPTURE)

clean:
	rm -f telnet-replay

.PHONY: all replay clean
