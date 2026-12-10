include ../Make.inc

CFLAGS-add += -I../src

all: robertson_dense

robertson_dense: robertson_dense.c
	$(MAKE) -C ../src
	$(CC) $(CPPFLAGS) $(CFLAGS-add) $(CFLAGS) -o $@ $< ../src/*.o -lm

demo: robertson_dense
	./robertson_dense 2000

clean:
	rm -f robertson_dense
