SRC := $(wildcard ../../src/mpack/*.c)

.PHONY: replay clean
replay: stream-replay
	./stream-replay

stream-replay: replay.c mpack-config.h $(SRC) $(wildcard ../../src/mpack/*.h)
	cc -O2 -Wall -DMPACK_HAS_CONFIG=1 -I. -I../../src/mpack replay.c $(SRC) -o stream-replay

clean:
	rm -f stream-replay
