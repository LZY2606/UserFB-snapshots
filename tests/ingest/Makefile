CC ?= cc
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
BIN ?= ingest

$(BIN): ingest.c ../../stb_vorbis.c
	$(CC) $(CFLAGS) -o $@ ingest.c -lm

run: $(BIN)
	./$(BIN) -c 4096 samples/*.ogg

clean:
	rm -rf $(BIN) $(BIN).dSYM

.PHONY: run clean
