# Standalone build of libaubio (no external audio libs) plus a click-track
# tempo check.  Usage:  make -C bench run
CC ?= cc
CFLAGS ?= -O2
DEFS = -DHAVE_STDLIB_H -DHAVE_STDIO_H -DHAVE_MATH_H -DHAVE_STRING_H \
       -DHAVE_LIMITS_H -DHAVE_STDARG_H -DHAVE_ERRNO_H -DHAVE_C99_VARARGS_MACROS
SRCDIR = ../src
BUILD = build
SRCS := $(shell cd $(SRCDIR) && find . -name '*.c' | sort)
OBJS := $(patsubst ./%.c,$(BUILD)/obj/%.o,$(SRCS))

all: $(BUILD)/libaubio.a $(BUILD)/tempocheck

$(BUILD)/obj/%.o: $(SRCDIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEFS) -I$(SRCDIR) -c $< -o $@

$(BUILD)/libaubio.a: $(OBJS)
	rm -f $@
	ar rcs $@ $(OBJS)

$(BUILD)/tempocheck: tempocheck.c $(BUILD)/libaubio.a
	$(CC) $(CFLAGS) -I$(SRCDIR) tempocheck.c $(BUILD)/libaubio.a -lm -o $@

run: all
	./$(BUILD)/tempocheck

clean:
	rm -rf $(BUILD)

.PHONY: all run clean
