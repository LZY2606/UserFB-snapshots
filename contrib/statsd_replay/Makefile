# Offline replay harness for the statsd plugin (no daemon, no sockets).
CC ?= cc
CFLAGS ?= -O2
TOP := ../..
CPPFLAGS += -DHAVE_CONFIG_H -I. -I$(TOP)/src -I$(TOP)/src/daemon
SRCS := replay.c \
	$(TOP)/src/utils/latency/latency.c \
	$(TOP)/src/utils/avltree/avltree.c \
	$(TOP)/src/utils/common/common.c \
	$(TOP)/src/utils/metadata/meta_data.c \
	$(TOP)/src/daemon/utils_time.c
HDRS := $(wildcard $(TOP)/src/*.c $(TOP)/src/utils/*/*.h $(TOP)/src/daemon/*.h)

statsd-replay: $(SRCS) $(HDRS) config.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(SRCS) -lm -lpthread

clean:
	rm -rf statsd-replay statsd-replay.dSYM

.PHONY: clean
