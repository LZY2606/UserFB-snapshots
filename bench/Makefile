CC ?= cc
CFLAGS ?= -O2

landuse: landuse.c ../tg.c ../tg.h
	$(CC) $(CFLAGS) -I.. -o $@ landuse.c ../tg.c -lm

run: landuse
	./landuse

clean:
	rm -f landuse

.PHONY: run clean
