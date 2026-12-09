CXX ?= c++
CXXFLAGS ?= -O2 -std=c++14 -Wall -Wextra
BUILD ?= build

.PHONY: repro basic clean

$(BUILD)/survey: examples/survey.cpp include/delaunator.hpp
	mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -Iinclude examples/survey.cpp -o $@

basic:
	mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -Iinclude examples/basic.cpp -o $(BUILD)/basic && $(BUILD)/basic

# timings for a few survey layouts, then exact checks of two small meshes
repro: $(BUILD)/survey
	$(BUILD)/survey time scatter 100000
	$(BUILD)/survey time oval 40000
	$(BUILD)/survey time ring 40000
	$(BUILD)/survey dump ring 2000 $(BUILD)/ring.bin
	$(BUILD)/survey dump transect 2500 $(BUILD)/transect.bin
	python3 scripts/check_mesh.py $(BUILD)/ring.bin $(BUILD)/transect.bin

clean:
	rm -rf $(BUILD)
