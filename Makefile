# Streaming TIN demo on top of libqhull_r (reentrant qhull library).
CC ?= cc
CFLAGS ?= -O2
LIBSRC = $(filter-out src/libqhull_r/rboxlib_r.c src/libqhull_r/userprintf_rbox_r.c,$(wildcard src/libqhull_r/*.c))

all: build/tinstream

build/tinstream: tools/tinstream.c $(LIBSRC) $(wildcard src/libqhull_r/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -w -Isrc -Isrc/libqhull_r $(LIBSRC) tools/tinstream.c -lm -o $@

build/survey.txt: build/tinstream
	./build/tinstream gen 11 20000 60000 > $@

bench: build/tinstream build/survey.txt
	./build/tinstream run build/survey.txt

clean:
	rm -rf build

.PHONY: all bench clean
