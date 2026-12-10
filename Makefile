CC = g++
AR = ar
PREFIX=/usr/local

# Uncomment one of the following to switch between debug and opt mode
#OPT = -O3 -DNDEBUG
OPT = -g -ggdb

OPENSSL_PREFIX ?= $(firstword $(wildcard /opt/homebrew/opt/openssl /usr/local/opt/openssl) /usr)

CFLAGS += --std=c++11 -fno-strict-aliasing -Wall -c -I. -I./include -I./src/ -I$(OPENSSL_PREFIX)/include $(OPT)

LDFLAGS+= -Wall -lpthread -L$(OPENSSL_PREFIX)/lib -lssl -lcrypto

LIBOBJECTS = \
	./src/hashutil.o \

HEADERS = $(wildcard src/*.h)
ALIB = libcuckoofilter.a

TEST = test

all: $(TEST)

ifeq ($(shell uname),Darwin)
PYLIB = python/libcfshim.dylib
else
PYLIB = python/libcfshim.so
endif

clean:
	rm -rf $(TEST) */*.o $(PYLIB) $(PYLIB).dSYM

# The shared library loaded by the dedupe service is performance-critical, so
# it is always built optimized (with assertions disabled) even while the rest
# of the tree keeps the debug $(OPT) above.
PYLIB_OPT = -O3 -DNDEBUG

# shared library loaded by python/cuckoo.py
pylib: $(PYLIB)

$(PYLIB): python/cfshim.cc $(HEADERS) Makefile
	$(CC) --std=c++11 -fno-strict-aliasing -Wall -fPIC -shared -I./src/ -I$(OPENSSL_PREFIX)/include $(PYLIB_OPT) python/cfshim.cc -o $@

test: example/test.o $(LIBOBJECTS) 
	$(CC) example/test.o $(LIBOBJECTS) $(LDFLAGS) -o $@

%.o: %.cc ${HEADERS} Makefile
	$(CC) $(CFLAGS) $< -o $@

$(ALIB): $(LIBOBJECTS)
	$(AR) rcs $@ $(LIBOBJECTS)

.PHONY: install pylib
install: $(ALIB)
	install -D -m 0755 $(HEADERS) -t $(DESTDIR)$(PREFIX)/include/cuckoofilter
	install -D -m 0755 $< -t $(DESTDIR)$(PREFIX)/lib

.PHONY: uninstall
uninstall:
	rm -f $(DESTDIR)$(PREFIX)/lib/$(ALIB)
	rm -rf $(DESTDIR)$(PREFIX)/include/cuckoofilter
