CXX ?= c++
CXXFLAGS ?= -O2 -ffast-math
NX ?= 64

natconv: natconv.cpp
	$(CXX) $(CXXFLAGS) -DNX=$(NX) -o $@ natconv.cpp

run: natconv
	./natconv 1e4 40000
	./natconv 1e5 40000

clean:
	rm -f natconv Data.dat

.PHONY: run clean
