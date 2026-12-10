CXX ?= c++
CXXFLAGS ?= -O2 -std=c++17
CPPFLAGS += -IClipper2Lib/include

LIB_SRC := $(wildcard Clipper2Lib/src/*.cpp)
LIB_OBJ := $(patsubst Clipper2Lib/src/%.cpp,build/obj/%.o,$(LIB_SRC))
HDRS := $(wildcard Clipper2Lib/include/clipper2/*.h)

.PHONY: all lib bench clean

all: build/corridor_bench

lib: build/libclipper2.a

build/obj/%.o: Clipper2Lib/src/%.cpp $(HDRS)
	@mkdir -p build/obj
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

build/libclipper2.a: $(LIB_OBJ)
	@rm -f $@
	ar rcs $@ $^

build/corridor_bench: corridor/corridor_bench.cpp corridor/trips.hpp build/libclipper2.a
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< build/libclipper2.a -o $@

bench: build/corridor_bench
	./build/corridor_bench long 20000
	./build/corridor_bench long 40000
	./build/corridor_bench fleet 1500
	./build/corridor_bench fleet 3000

clean:
	rm -rf build
