CXX ?= c++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra
CPPFLAGS += -Iinclude -Itess

LIB_SRC := $(wildcard tess/*.cpp)
LIB_OBJ := $(patsubst tess/%.cpp,build/obj/%.o,$(LIB_SRC))

.PHONY: all lib bench test clean

all: build/tess_bench build/tess_test

lib: build/libtess.a

build/obj/%.o: tess/%.cpp tess/tess.hpp include/mapbox/earcut.hpp
	@mkdir -p build/obj
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

build/libtess.a: $(LIB_OBJ)
	@rm -f $@
	ar rcs $@ $^

build/tess_bench: bench/tess_bench.cpp bench/workloads.hpp bench/alloc_counter.hpp build/libtess.a
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libtess.a -o $@

build/tess_test: tests/tess_test.cpp bench/workloads.hpp build/libtess.a
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libtess.a -o $@

bench: build/tess_bench
	./build/tess_bench

test: build/tess_test
	./build/tess_test

clean:
	rm -rf build
