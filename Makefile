CXX      ?= c++
CXXFLAGS ?= -O2 -DNDEBUG
CXXSTD   ?= -std=c++17
BUILD    := build
SRCS     := tools/nbrgraph/main.cpp tools/nbrgraph/nbr_graph.cpp
HDRS     := include/nanoflann.hpp tools/nbrgraph/nbr_graph.hpp tools/nbrgraph/alloc_counter.hpp

.PHONY: all bench clean

all: $(BUILD)/nbrgraph

$(BUILD)/nbrgraph: $(SRCS) $(HDRS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) -Iinclude -o $@ $(SRCS) -lpthread

# Nightly batch shape: 14 frames of 4000 clustered 8-d feature vectors.
bench: $(BUILD)/nbrgraph
	./$(BUILD)/nbrgraph --synth blobs:14:4000:8:7 --radius 0.6 --max-nbrs 16 --k 8 --stats | tail -n 1

clean:
	rm -rf $(BUILD)
