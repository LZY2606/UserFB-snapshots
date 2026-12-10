CXX ?= c++
CXXFLAGS ?= -O2 -std=c++17
INCLUDES = -Iinclude -Ithird_party/gcem/include

build/count_models: examples/count_models.cpp $(shell find include -name '*.hpp' -o -name '*.ipp')
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@

.PHONY: demo clean
demo: build/count_models
	./build/count_models

clean:
	rm -rf build
