# Independent timer/CSM micro-cycle regression for Nuked OPN2.
#
#   make            # full gate: normal library + baseline + 3 fault variants
#   make check      # normal timing suite (must pass)
#   make mutation   # each injected fault must be caught by a concrete assertion
#
# The mutation target deliberately requires every variant binary to exit
# non-zero AND print a FAIL line naming the violated assertion. A timeout,
# crash or variant marker would not satisfy it.

CC      ?= cc
CFLAGS  ?= -std=c99 -Wall -Wextra -O2
CPPFLAGS ?= -Itests -I.
BUILD   := build
MUTDIR  := build/mut
MUTATIONS := load_early timerb_drop_carry csm_pulse_long

TIMING_SRC := tests/test_opn2_timing.c tests/opn2_refmodel.h tests/opn2_probe.h

.PHONY: all check baseline mutation clean

all: check baseline mutation

$(BUILD) $(MUTDIR):
	mkdir -p $@

# ---- normal, unmodified library -------------------------------------------
$(BUILD)/test_timing: $(TIMING_SRC) ym3438.c ym3438.h | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) tests/test_opn2_timing.c ym3438.c -o $@

check: $(BUILD)/test_timing
	$(BUILD)/test_timing

$(BUILD)/baseline: task_support/baseline.c ym3438.c ym3438.h | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) task_support/baseline.c ym3438.c -o $@

baseline: $(BUILD)/baseline
	$(BUILD)/baseline

# ---- fault injection -------------------------------------------------------
$(BUILD)/mutate: tests/mutate.c | $(BUILD)
	$(CC) $(CFLAGS) $(CPPFLAGS) tests/mutate.c -o $@

# generate every mutated source copy in the throwaway build tree
.PHONY: mut-src
mut-src: $(BUILD)/mutate | $(MUTDIR)
	@for m in $(MUTATIONS); do \
	  $(BUILD)/mutate ym3438.c $(MUTDIR)/ym3438_$$m.c $$m; \
	done

# Each variant is compiled from the same test sources against one mutated
# ym3438.c. It must fail on a named assertion; grep enforces that the failure is
# a real state/sound check rather than a crash or a timeout.
mutation: mut-src
	@status=0; \
	for m in $(MUTATIONS); do \
	  echo "=== mutation: $$m ==="; \
	  $(CC) $(CFLAGS) $(CPPFLAGS) tests/test_opn2_timing.c \
	      $(MUTDIR)/ym3438_$$m.c -o $(MUTDIR)/test_$$m || { echo "compile FAILED: $$m"; status=1; continue; }; \
	  $(MUTDIR)/test_$$m > $(MUTDIR)/out_$$m.log 2>&1; rc=$$?; \
	  if [ $$rc -ne 0 ] && grep -q '^FAIL' $(MUTDIR)/out_$$m.log; then \
	    grep '^FAIL' $(MUTDIR)/out_$$m.log | head -1 | sed "s/^/caught /"; \
	    echo "variant $$m correctly rejected"; \
	  else \
	    echo "ERROR: mutation $$m not caught by a concrete assertion (rc=$$rc)"; \
	    cat $(MUTDIR)/out_$$m.log; status=1; \
	  fi; \
	done; \
	if [ $$status -eq 0 ]; then echo "ALL_MUTATIONS_CAUGHT"; fi; \
	exit $$status

clean:
	rm -rf $(BUILD)
