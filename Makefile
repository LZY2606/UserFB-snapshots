CC      ?= cc
CFLAGS  ?= -O2 -g
GLIB_CFLAGS := $(shell pkg-config --cflags glib-2.0)
GLIB_LIBS   := $(shell pkg-config --libs glib-2.0)
GLIB_INC    := $(shell pkg-config --variable=includedir glib-2.0)/glib-2.0/glib

all: build/markup-replay

build/gmarkup.o: glib/gmarkup.c glib/gmarkup.h
	@mkdir -p build
	$(CC) $(CFLAGS) -DGLIB_COMPILATION -Ishim -Iglib -I$(GLIB_INC) $(GLIB_CFLAGS) -c glib/gmarkup.c -o $@

build/markup-replay: tools/markup-replay.c build/gmarkup.o
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) tools/markup-replay.c build/gmarkup.o $(GLIB_LIBS) -o $@

demo: build/markup-replay
	sh tools/demo.sh

clean:
	rm -rf build

.PHONY: all demo clean
