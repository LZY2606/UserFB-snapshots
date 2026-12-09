# This makefile only makes the unit test and the heap check tool. It does not make the PNG codec itself as shared or static library.
# That is because:
# LodePNG itself has only 1 source file (lodepng.cpp, can be renamed to
# lodepng.c) and is intended to be included as source file in other projects and
# their build system directly.


CC ?= gcc
CXX ?= g++

override CFLAGS := -W -Wall -Wextra -ansi -pedantic -O3 -Wno-unused-function $(CFLAGS)
override CXXFLAGS := -W -Wall -Wextra -ansi -pedantic -O3 $(CXXFLAGS)

all: unittest

# Heap usage of decoding the sample PNGs (one line per file: error code, peak bytes, allocation calls).
heapcheck: tools/pngheap
	./tools/pngheap tools/samples/legit/*.png tools/samples/bad/*.png

tools/pngheap: tools/pngheap.cpp lodepng.cpp lodepng.h
	$(CXX) -I ./ -O2 -DLODEPNG_NO_COMPILE_ALLOCATORS tools/pngheap.cpp lodepng.cpp -o $@

%.o: %.cpp
	@mkdir -p `dirname $@`
	$(CXX) -I ./ $(CXXFLAGS) -c $< -o $@

unittest: lodepng.o lodepng_util.o lodepng_unittest.o
	$(CXX) $^ $(CXXFLAGS) -o $@

clean:
	rm -f tools/pngheap unittest lodepng_unittest.o lodepng.o lodepng_util.o
