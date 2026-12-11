# Minimal build : static library + streaming demo
CC      ?= cc
CFLAGS  ?= -O3
CFLAGS  += -Wall -Wextra
AR      ?= ar

all: libxxhash.a stream_demo

xxhash.o: xxhash.c xxhash.h
	$(CC) $(CFLAGS) -c xxhash.c -o $@

libxxhash.a: xxhash.o
	$(AR) rcs $@ $^

stream_demo: demo/stream_demo.c libxxhash.a
	$(CC) $(CFLAGS) -I. demo/stream_demo.c libxxhash.a -o $@

demo: stream_demo
	-./stream_demo
	-./stream_demo -m

clean:
	rm -f xxhash.o libxxhash.a stream_demo

.PHONY: all demo clean
