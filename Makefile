# Plain build (no autotools). PCRE2 is located with pkg-config; the PCRE1 calls
# ag makes are provided by compat/.
CC ?= cc
PCRE2_CFLAGS := $(shell pkg-config --cflags libpcre2-8)
PCRE2_LIBS := $(shell pkg-config --libs libpcre2-8)
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu99 -D_GNU_SOURCE -Isrc -Icompat $(PCRE2_CFLAGS) -Wall -Wno-unused-parameter
LDLIBS += $(PCRE2_LIBS) -lz -lpthread

SRCS := src/ignore.c src/log.c src/options.c src/print.c src/print_w32.c src/scandir.c \
        src/search.c src/lang.c src/util.c src/decompress.c src/main.c src/zfile.c \
        compat/pcre_compat.c
OBJS := $(SRCS:.c=.o)

all: ag

ag: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDLIBS)

%.o: %.c src/*.h compat/pcre.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f ag $(OBJS)

.PHONY: all clean
