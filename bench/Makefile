# Radical tessellation timing check for polydisperse packings
include ../config.mk

all: inclusions

../src/libvoro++.a:
	$(MAKE) -C ../src libvoro++.a

inclusions: inclusions.cc ../src/libvoro++.a
	$(CXX) $(CFLAGS) -I../src -o inclusions inclusions.cc ../src/libvoro++.a

run: inclusions
	./inclusions 30 0 0
	./inclusions 30 3 6

clean:
	rm -f inclusions

.PHONY: all run clean
