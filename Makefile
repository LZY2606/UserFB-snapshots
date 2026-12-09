# Stand-alone build of the rANS-Nx16 codec (no autotools needed).
CC      ?= cc
CFLAGS  ?= -O2 -g
CPPFLAGS += -I. -Ihtscodecs

LIB_OBJS = htscodecs/pack.o htscodecs/rle.o htscodecs/utils.o \
           htscodecs/rANS_static4x16pr.o htscodecs/rANS_static32x16pr.o \
           htscodecs/rANS_static32x16pr_neon.o

all: libhtscodecs.a tests/rans4x16pr tests/replay/replay

lib: libhtscodecs.a

libhtscodecs.a: $(LIB_OBJS)
	rm -f $@
	ar rcs $@ $(LIB_OBJS)

tests/rans4x16pr: tests/rANS_static4x16pr_test.c libhtscodecs.a
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< libhtscodecs.a -lm -lpthread

tests/replay/replay: tests/replay/replay.c libhtscodecs.a
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< libhtscodecs.a -lm -lpthread

%.o: %.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(LIB_OBJS) libhtscodecs.a tests/rans4x16pr tests/replay/replay
	rm -rf tests/*.dSYM tests/replay/*.dSYM

.PHONY: all lib clean
