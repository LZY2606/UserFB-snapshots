# Validation harness for the reworked tempo/beat tracking.
#
#   make            build everything
#   make acceptance full accuracy/beat/cross-config acceptance grid
#   make cpu        old (git HEAD) vs new internal CPU time at fine hops
#   make edge       robustness / boundary / public-API checks
#   make check      run all of the above
#
# Uses only the toolchain cc + ar; no external audio libraries are required.
CC ?= cc
CFLAGS ?= -O2
DEFS = -DHAVE_STDLIB_H -DHAVE_STDIO_H -DHAVE_MATH_H -DHAVE_STRING_H \
       -DHAVE_LIMITS_H -DHAVE_STDARG_H -DHAVE_ERRNO_H -DHAVE_C99_VARARGS_MACROS
SRCDIR = ../src
INC = -I$(SRCDIR)

NEW_OBJS := $(patsubst $(SRCDIR)/%.c,build/new/obj/%.o,$(shell find $(SRCDIR) -name '*.c'))
OLD_OBJS := $(filter-out build/new/obj/tempo/beattracking.o,$(NEW_OBJS)) build/old/obj/beattracking.o

all: build/acceptance build/edge build/wrongparams build/cpu_new build/cpu_old

build/new/obj/%.o: $(SRCDIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEFS) $(INC) -c $< -o $@

build/new/libaubio.a: $(NEW_OBJS)
	@mkdir -p $(dir $@)
	rm -f $@
	ar rcs $@ $(NEW_OBJS)

# baseline beattracking taken verbatim from git HEAD
build/old/beattracking.c:
	@mkdir -p $(dir $@)
	git -C .. show HEAD:src/tempo/beattracking.c > $@

build/old/obj/beattracking.o: build/old/beattracking.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEFS) $(INC) -c $< -o $@

build/old/libaubio.a: $(NEW_OBJS) build/old/obj/beattracking.o
	@mkdir -p $(dir $@)
	rm -f $@
	ar rcs $@ $(OLD_OBJS)

build/acceptance: acceptance.c build/new/libaubio.a
	$(CC) $(CFLAGS) $(INC) acceptance.c build/new/libaubio.a -lm -o $@

build/edge: edge.c build/new/libaubio.a
	$(CC) $(CFLAGS) -DAUBIO_UNSTABLE=1 $(INC) edge.c build/new/libaubio.a -lm -o $@

build/wrongparams: wrongparams.c build/new/libaubio.a
	$(CC) $(CFLAGS) $(INC) wrongparams.c build/new/libaubio.a -lm -o $@

build/cpu_new: cpucheck.c build/new/libaubio.a
	$(CC) $(CFLAGS) $(INC) cpucheck.c build/new/libaubio.a -lm -o $@

build/cpu_old: cpucheck.c build/old/libaubio.a
	$(CC) $(CFLAGS) $(INC) cpucheck.c build/old/libaubio.a -lm -o $@

acceptance: build/acceptance
	./build/acceptance

edge: build/edge
	./build/edge

wrongparams: build/wrongparams
	./build/wrongparams

cpu: build/cpu_new build/cpu_old
	@echo "=== OLD (git HEAD, O(n^2) autocorr + SICFB) ==="
	./build/cpu_old
	@echo "=== NEW (FFT autocorr) ==="
	./build/cpu_new

check: all
	@$(MAKE) --no-print-directory acceptance
	@$(MAKE) --no-print-directory edge
	@$(MAKE) --no-print-directory wrongparams
	@$(MAKE) --no-print-directory cpu

clean:
	rm -rf build

.PHONY: all acceptance edge wrongparams cpu check clean
