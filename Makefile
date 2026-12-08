CC ?= cc
CFLAGS ?= -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter
CPPFLAGS += -Iinclude
BUILD := build

LIB_SRCS := source/event_stream.c source/event_stream_reader.c deps/aws-lite/common.c
LIB_OBJS := $(LIB_SRCS:%.c=$(BUILD)/%.o)

.PHONY: all clean samples repro repro-mem

all: $(BUILD)/libaws-c-event-stream.a $(BUILD)/event_stream_pipe $(BUILD)/es_replay

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/libaws-c-event-stream.a: $(LIB_OBJS)
	rm -f $@
	ar rcs $@ $^

$(BUILD)/event_stream_pipe: bin/event_stream_pipe.c $(BUILD)/libaws-c-event-stream.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(BUILD)/libaws-c-event-stream.a -o $@

$(BUILD)/es_replay: bin/es_replay.c $(BUILD)/libaws-c-event-stream.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(BUILD)/libaws-c-event-stream.a -o $@

samples/session.es: scripts/gen_stream.py
	python3 scripts/gen_stream.py --messages 40 --seed 7 --out $@

$(BUILD)/large.es: scripts/gen_stream.py
	@mkdir -p $(BUILD)
	python3 scripts/gen_stream.py --messages 6 --payload-kib 12000 --seed 11 --out $@

# replay the sample session into the streaming decoder with several network chunk sizes
repro: all samples/session.es
	@for c in 0 1 5 7 13 512 1460; do ./$(BUILD)/es_replay --chunk $$c samples/session.es | tail -n 1; done

# decode a recording of large messages with the CLI and report its peak resident set size
repro-mem: all $(BUILD)/large.es
	@./scripts/peak_rss.sh ./$(BUILD)/event_stream_pipe < $(BUILD)/large.es

clean:
	rm -rf $(BUILD)
