# Standalone build of the library + replay tool, no autotools needed.
#   make -f tools/demo.mk          build tools/wsreplay
#   make -f tools/demo.mk demo     replay the sample captures in a few ways
CC ?= cc
CFLAGS ?= -O2 -g -Wall
B := tools/build
CPPFLAGS += -DHAVE_ARPA_INET_H -DHAVE_NETINET_IN_H -Ilib/includes -I$(B)/include -Ilib
LIBSRC := $(wildcard lib/*.c)
LIBOBJ := $(patsubst lib/%.c,$(B)/%.o,$(LIBSRC))

all: tools/wsreplay

$(B)/include/wslay/wslayver.h:
	mkdir -p $(dir $@)
	printf '#ifndef WSLAYVER_H\n#define WSLAYVER_H\n#define WSLAY_VERSION "dev"\n#endif\n' > $@

$(B)/%.o: lib/%.c $(B)/include/wslay/wslayver.h $(wildcard lib/*.h) lib/includes/wslay/wslay.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

tools/wsreplay: tools/wsreplay.c $(LIBOBJ)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tools/wsreplay.c $(LIBOBJ)

demo: tools/wsreplay
	@for f in "-s tools/samples/chat-from-browser.cap" "-c tools/samples/answer-from-model.cap"; do \
	  echo "== $$f"; \
	  printf '  whole           : '; tools/wsreplay -q $$f; \
	  for a in "-n 1500 -b 4 -r 1" "-n 9 -b 16 -r 2" "-n 3 -b 32 -r 3"; do \
	    printf '  %-16s: ' "$$a"; tools/wsreplay -q $$a $$f; \
	  done; \
	done

clean:
	rm -rf $(B) tools/wsreplay

.PHONY: all demo clean
