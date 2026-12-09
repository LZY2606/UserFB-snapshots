# Heap replay for the streaming unpacker.  `make -C tools replay`
CC      ?= cc
CFLAGS  ?= -O2 -g
ROOT    := ..
OUT     := build
GEN     := $(OUT)/gen/msgpack
INC     := -I$(ROOT)/include -I$(OUT)/gen -I$(GEN)
LIBSRC  := $(wildcard $(ROOT)/src/*.c)
METER   := -include alloc_meter.h

all: $(OUT)/feed_replay

$(GEN)/sysdep.h: $(ROOT)/cmake/sysdep.h.in
	@mkdir -p $(GEN)
	sed -e 's/@MSGPACK_ENDIAN_BIG_BYTE@/0/' -e 's/@MSGPACK_ENDIAN_LITTLE_BYTE@/1/' $< > $@

$(GEN)/pack_template.h: $(ROOT)/cmake/pack_template.h.in
	@mkdir -p $(GEN)
	sed -e 's/@MSGPACK_ENDIAN_BIG_BYTE@/0/' -e 's/@MSGPACK_ENDIAN_LITTLE_BYTE@/1/' $< > $@

HDRS := $(GEN)/sysdep.h $(GEN)/pack_template.h $(wildcard $(ROOT)/include/msgpack/*.h)

$(OUT)/feed_replay: feed_replay.c stream_gen.c alloc_meter.c $(LIBSRC) $(HDRS) alloc_meter.h
	@mkdir -p $(OUT)/obj
	for f in $(LIBSRC); do \
	  $(CC) $(CFLAGS) $(INC) $(METER) -c $$f -o $(OUT)/obj/lib_$$(basename $$f .c).o || exit 1; \
	done
	$(CC) $(CFLAGS) $(INC) $(METER) -c feed_replay.c -o $(OUT)/obj/feed_replay.o
	$(CC) $(CFLAGS) $(INC) -c stream_gen.c -o $(OUT)/obj/stream_gen.o
	$(CC) $(CFLAGS) -c alloc_meter.c -o $(OUT)/obj/alloc_meter.o
	$(CC) $(CFLAGS) -o $@ $(OUT)/obj/*.o

replay: $(OUT)/feed_replay
	./$(OUT)/feed_replay

clean:
	rm -f $(OUT)/obj/*.o $(OUT)/feed_replay

.PHONY: all replay clean
