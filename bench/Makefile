# Standalone static build of the library (no CMake needed) and
# the fleet replay driver. `make -C bench run` builds and replays the default
# workload.
CXX ?= c++
CXXFLAGS ?= -O2 -std=c++14
ROOT := ..
SRCS := $(wildcard $(ROOT)/src/rtree/*.cc) \
        $(wildcard $(ROOT)/src/mvrtree/*.cc) \
        $(wildcard $(ROOT)/src/tprtree/*.cc) \
        $(wildcard $(ROOT)/src/storagemanager/*.cc) \
        $(wildcard $(ROOT)/src/spatialindex/*.cc) \
        $(wildcard $(ROOT)/src/capi/*.cc) \
        $(ROOT)/src/tools/Tools.cc
OBJDIR := obj
OBJS := $(patsubst $(ROOT)/src/%.cc,$(OBJDIR)/%.o,$(SRCS))
CPPFLAGS += -I$(ROOT)/include -I$(ROOT)/src -DHAVE_SRAND48=1

all: track_ingest

$(OBJDIR)/%.o: $(ROOT)/src/%.cc
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

libsidx_bench.a: $(OBJS)
	rm -f $@
	ar rcs $@ $(OBJS)

track_ingest: track_ingest.cc libsidx_bench.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< libsidx_bench.a -o $@

run: track_ingest
	./track_ingest $(ARGS)

clean:
	rm -rf $(OBJDIR) libsidx_bench.a track_ingest

.PHONY: all run clean
