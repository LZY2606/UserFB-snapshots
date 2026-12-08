# Header-only library; only the example drivers are built here.
# Other Boost libraries (uBLAS, Range, ...) come from the system install.
CXX      ?= c++
BOOST_INC ?= $(shell for d in /opt/homebrew/include /usr/local/include /usr/include; do [ -f $$d/boost/version.hpp ] && echo $$d && break; done)
CXXFLAGS ?= -O2
BASEFLAGS = -std=c++17 -Iinclude -isystem $(BOOST_INC) -DBOOST_UBLAS_NDEBUG
SANFLAGS  = -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined

BUILD = build

.PHONY: demo asan clean
demo: $(BUILD)/stiff_kinetics
	./$(BUILD)/stiff_kinetics all

asan: $(BUILD)/stiff_kinetics_asan
	ASAN_OPTIONS=detect_leaks=0 ./$(BUILD)/stiff_kinetics_asan all

$(BUILD)/stiff_kinetics: examples/stiff_kinetics/main.cpp $(shell find include -name '*.hpp')
	@mkdir -p $(BUILD)
	$(CXX) $(BASEFLAGS) $(CXXFLAGS) -o $@ $<

$(BUILD)/stiff_kinetics_asan: examples/stiff_kinetics/main.cpp $(shell find include -name '*.hpp')
	@mkdir -p $(BUILD)
	$(CXX) $(BASEFLAGS) $(SANFLAGS) -o $@ $<

clean:
	rm -rf $(BUILD)
