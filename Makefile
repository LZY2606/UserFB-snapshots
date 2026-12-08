CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -std=c99 -D_POSIX_C_SOURCE=199309L -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE

all: nmea_replay

nmea_replay: tools/nmea_replay.c minmea_stream.c minmea_stream.h minmea.c minmea.h
	$(CC) $(CFLAGS) -I. -o $@ tools/nmea_replay.c minmea_stream.c minmea.c -lm

replay: nmea_replay
	./nmea_replay data/ublox_mixed.nmea

clean:
	rm -rf nmea_replay nmea_replay.dSYM

.PHONY: all replay clean
