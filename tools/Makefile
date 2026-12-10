# Heap replay for the streaming unpacker.  `make -C tools replay`
CC      ?= cc
CFLAGS  ?= -O2 -g
ROOT    := ..
OUT     := build
GEN     := $(OUT)/gen/msgpack
INC     := -I$(ROOT)/include -I$(OUT)/gen -I$(GEN)
LIBSRC  := $(wildcard $(ROOT)/src/*.c)
METER   := -include alloc_meter.h
HDRS := $(GEN)/sysdep.h $(GEN)/pack_template.h $(wildcard $(ROOT)/include/msgpack/*.h)

all: $(OUT)/feed_replay $(OUT)/parity_test $(OUT)/peak_sweep

# Each tool is linked from the object files built for it; force that rule
# rather than letting make's built-in "link the .c directly" rule fire.
$(OUT)/feed_replay: $(HDRS) FORCE
	@mkdir -p $(OUT)/obj
	for f in $(LIBSRC); do \
	  $(CC) $(CFLAGS) $(INC) $(METER) -c $$f -o $(OUT)/obj/lib_$$(basename $$f .c).o || exit 1; \
	done
	$(CC) $(CFLAGS) $(INC) $(METER) -c feed_replay.c -o $(OUT)/obj/feed_replay.o
	$(CC) $(CFLAGS) $(INC) -c stream_gen.c -o $(OUT)/obj/stream_gen.o
	$(CC) $(CFLAGS) -c alloc_meter.c -o $(OUT)/obj/alloc_meter.o
	$(CC) $(CFLAGS) -o $@ $(OUT)/obj/feed_replay.o $(OUT)/obj/stream_gen.o $(OUT)/obj/lib_*.o $(OUT)/obj/alloc_meter.o

$(OUT)/parity_test: $(HDRS) FORCE
	@mkdir -p $(OUT)/obj
	for f in $(LIBSRC); do \
	  $(CC) $(CFLAGS) $(INC) $(METER) -c $$f -o $(OUT)/obj/lib_$$(basename $$f .c).o || exit 1; \
	done
	$(CC) $(CFLAGS) $(INC) -c parity_test.c -o $(OUT)/obj/parity_test.o
	$(CC) $(CFLAGS) -c alloc_meter.c -o $(OUT)/obj/alloc_meter.o
	$(CC) $(CFLAGS) -o $@ $(OUT)/obj/parity_test.o $(OUT)/obj/lib_*.o $(OUT)/obj/alloc_meter.o

$(OUT)/peak_sweep: $(HDRS) FORCE
	@mkdir -p $(OUT)/obj
	for f in $(LIBSRC); do \
	  $(CC) $(CFLAGS) $(INC) $(METER) -c $$f -o $(OUT)/obj/lib_$$(basename $$f .c).o || exit 1; \
	done
	$(CC) $(CFLAGS) $(INC) -c peak_sweep.c -o $(OUT)/obj/peak_sweep.o
	$(CC) $(CFLAGS) $(INC) -c stream_gen.c -o $(OUT)/obj/stream_gen.o
	$(CC) $(CFLAGS) -c alloc_meter.c -o $(OUT)/obj/alloc_meter.o
	$(CC) $(CFLAGS) -o $@ $(OUT)/obj/peak_sweep.o $(OUT)/obj/stream_gen.o $(OUT)/obj/lib_*.o $(OUT)/obj/alloc_meter.o

FORCE:

$(GEN)/sysdep.h: $(ROOT)/cmake/sysdep.h.in
	@mkdir -p $(GEN)
	sed -e 's/@MSGPACK_ENDIAN_BIG_BYTE@/0/' -e 's/@MSGPACK_ENDIAN_LITTLE_BYTE@/1/' $< > $@

$(GEN)/pack_template.h: $(ROOT)/cmake/pack_template.h.in
	@mkdir -p $(GEN)
	sed -e 's/@MSGPACK_ENDIAN_BIG_BYTE@/0/' -e 's/@MSGPACK_ENDIAN_LITTLE_BYTE@/1/' $< > $@


replay: $(OUT)/feed_replay
	./$(OUT)/feed_replay

sweep: $(OUT)/peak_sweep
	./$(OUT)/peak_sweep

parity: $(OUT)/parity_test
	./$(OUT)/parity_test

clean:
	rm -f $(OUT)/obj/*.o $(OUT)/feed_replay $(OUT)/parity_test $(OUT)/peak_sweep

.PHONY: all replay parity sweep clean
