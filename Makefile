CC      ?= cc
CFLAGS  ?= -O2 -g
GLIB_CFLAGS := $(shell pkg-config --cflags glib-2.0)
GLIB_LIBS   := $(shell pkg-config --libs glib-2.0)
GLIB_INC    := $(shell pkg-config --variable=includedir glib-2.0)/glib-2.0/glib

all: build/markup-replay build/mem-rss build/stream-check build/fuzz-check build/subparser-check build/api-smoke build/reuse-check

build/gmarkup.o: glib/gmarkup.c glib/gmarkup.h
	@mkdir -p build
	$(CC) $(CFLAGS) -DGLIB_COMPILATION -Ishim -Iglib -I$(GLIB_INC) $(GLIB_CFLAGS) -c glib/gmarkup.c -o $@

build/markup-replay: tools/markup-replay.c build/gmarkup.o
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) tools/markup-replay.c build/gmarkup.o $(GLIB_LIBS) -o $@

build/mem-rss: tools/mem-rss.c build/gmarkup.o
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) tools/mem-rss.c build/gmarkup.o $(GLIB_LIBS) -o $@

build/stream-check: tools/stream-check.c build/gmarkup.o
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) tools/stream-check.c build/gmarkup.o $(GLIB_LIBS) -o $@

build/fuzz-check: tools/fuzz-check.c build/gmarkup.o
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) tools/fuzz-check.c build/gmarkup.o $(GLIB_LIBS) -o $@

build/subparser-check: tools/subparser-check.c build/gmarkup.o
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) tools/subparser-check.c build/gmarkup.o $(GLIB_LIBS) -o $@

build/api-smoke: tools/api-smoke.c build/gmarkup.o
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) tools/api-smoke.c build/gmarkup.o $(GLIB_LIBS) -o $@

build/reuse-check: tools/reuse-check.c build/gmarkup.o
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) tools/reuse-check.c build/gmarkup.o $(GLIB_LIBS) -o $@

check: build/stream-check build/fuzz-check build/subparser-check build/api-smoke build/reuse-check
	./build/stream-check
	./build/fuzz-check
	./build/subparser-check
	./build/api-smoke
	./build/reuse-check

demo: build/markup-replay build/mem-rss
	sh tools/demo.sh

clean:
	rm -rf build

.PHONY: all check demo clean
