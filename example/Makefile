##
## blzpack - BriefLZ example
##
## GCC Makefile
##

.SUFFIXES:

.PHONY: clean all bench replay

CFLAGS = -std=c99 -Wall -Wno-unused-function -msse2 -mfpmath=sse -O3 -flto
CPPFLAGS = -DNDEBUG -I../include

ifeq ($(OS),Windows_NT)
  LDFLAGS += -static
  ifeq ($(CC),cc)
    CC = gcc
  endif
endif

objs = blzpack.o parg.o brieflz.o depack.o depacks.o

target = blzpack

all: $(target)

%.o : %.c
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

%.o : ../src/%.c
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

$(target): $(objs)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

BENCH_CFLAGS = -std=c99 -O2

bench_safe: bench_safe.c ../src/brieflz.c ../src/depack.c ../src/depacks.c ../include/brieflz.h
	$(CC) $(BENCH_CFLAGS) $(CPPFLAGS) bench_safe.c ../src/brieflz.c ../src/depack.c ../src/depacks.c -o $@

bench: bench_safe
	./bench_safe

replay:
	./replay.sh

clean:
	$(RM) $(objs) $(target) bench_safe

blzpack.o: ../include/brieflz.h parg.h
parg.o: parg.h
brieflz.o: ../include/brieflz.h
depack.o: ../include/brieflz.h
depacks.o: ../include/brieflz.h
