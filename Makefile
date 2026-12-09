# Minimal query-only build (no boost / compression).
CXX ?= c++
CXXFLAGS ?= -O3 -DNDEBUG -w
CPPFLAGS += -I. -DKENLM_MAX_ORDER=6 -MMD -MP
SRCS := $(wildcard util/double-conversion/*.cc) $(filter-out util/parallel_read.cc,$(wildcard util/*.cc)) $(filter-out %_main.cc,$(wildcard lm/*.cc))
OBJS := $(SRCS:.cc=.o)

all: bin/query bin/build_binary

bin/query: lm/query_main.o $(OBJS)
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) -o $@ $^

bin/build_binary: lm/build_binary_main.o $(OBJS)
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) -o $@ $^

%.o: %.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(OBJS:.o=.d) lm/query_main.d lm/build_binary_main.d lm/query_main.o lm/build_binary_main.o bin/query bin/build_binary

.PHONY: all clean

-include $(OBJS:.o=.d) lm/query_main.d lm/build_binary_main.d
