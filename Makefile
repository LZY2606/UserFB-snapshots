CXX ?= c++
CXXFLAGS ?= -O2 -g -std=c++11
SAMPLES := $(sort $(wildcard tools/samples/*.exr))

all: exrscan

exrscan: tools/exrscan.cc tinyexr.h exr_reader.hh streamreader.hh
	$(CXX) $(CXXFLAGS) -I. tools/exrscan.cc -lz -o $@

scan: exrscan
	./exrscan $(SAMPLES)

clean:
	rm -f exrscan

.PHONY: all scan clean
