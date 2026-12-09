# Offline replay harness for the ptpd2 servo / filter code.
#
#   make -C replay run            replay the bundled scenarios
#   ./replay/ptp_replay FILE      replay your own scenario file
#   ./replay/ptp_replay -vv FILE  per-Sync trace
CC      ?= cc
CFLAGS  ?= -O2
CPPFLAGS += -I. -I../src -DHAVE_CONFIG_H -DPTPD_STATISTICS -D_GNU_SOURCE
LDLIBS  += -lm

SRCS = ptp_replay.c \
       ../src/dep/servo.c \
       ../src/arith.c \
       ../src/dep/statistics.c \
       ../src/dep/outlierfilter.c

all: ptp_replay

# always rebuilt: the whole thing compiles in well under a second
ptp_replay: FORCE
	$(CC) $(CPPFLAGS) $(CFLAGS) -w -o $@ $(SRCS) $(LDLIBS)

run: ptp_replay
	./ptp_replay scenarios.txt

clean:
	rm -rf ptp_replay ptp_replay.dSYM

FORCE:
.PHONY: all run clean FORCE
