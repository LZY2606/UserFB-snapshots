#!/usr/bin/make -f
#
# Build and run the sample-accurate VST3 parameter tests without a commercial host, sound card or GUI.
# It builds two small UI-less VST3 plugins from the same DSP source (feature enabled and disabled),
# plus a C++ fake host that drives the real exported VST3 processor interface.

ROOT    := ../..
DIST    := $(ROOT)/distrho
DGL     := $(ROOT)/dgl
PUGL    := $(DGL)/src/pugl-upstream/include
TRAVESTY:= $(DIST)/src
BUILD   := build
BIN     := $(BUILD)/bin

CXX      ?= clang++
CXXFLAGS := -std=c++14 -Wall -Wextra -Wno-unused-parameter
INCLUDES := -I$(DIST) -I$(DGL) -I$(PUGL)

# --------------------------------------------------------------------------------------------------------------------

all: test

$(BUILD) $(BIN):
	mkdir -p $@

$(BIN): $(BUILD)

# ---- VST3 plugin, sample-accurate feature ENABLED ---------------------------------------------------------------

$(BUILD)/main_on.o: $(DIST)/DistrhoPluginMain.cpp plugins/on/DistrhoPluginInfo.h | $(BUILD)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -Iplugins/on -DDISTRHO_PLUGIN_TARGET_VST3 -c $< -o $@

$(BUILD)/plugin_on.o: plugins/SegmentedTestPlugin.cpp plugins/on/DistrhoPluginInfo.h | $(BUILD)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -Iplugins/on -DDISTRHO_PLUGIN_TARGET_VST3 -c $< -o $@

$(BIN)/segmented_on.dylib: $(BUILD)/main_on.o $(BUILD)/plugin_on.o | $(BIN)
	$(CXX) -dynamiclib $^ -Wl,-exported_symbols_list,$(ROOT)/utils/symbols/vst3.exp -o $@

# ---- VST3 plugin, sample-accurate feature DISABLED (historical behaviour) ----------------------------------------

$(BUILD)/main_off.o: $(DIST)/DistrhoPluginMain.cpp plugins/off/DistrhoPluginInfo.h | $(BUILD)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -Iplugins/off -DDISTRHO_PLUGIN_TARGET_VST3 -c $< -o $@

$(BUILD)/plugin_off.o: plugins/SegmentedTestPlugin.cpp plugins/off/DistrhoPluginInfo.h | $(BUILD)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -Iplugins/off -DDISTRHO_PLUGIN_TARGET_VST3 -c $< -o $@

$(BIN)/segmented_off.dylib: $(BUILD)/main_off.o $(BUILD)/plugin_off.o | $(BIN)
	$(CXX) -dynamiclib $^ -Wl,-exported_symbols_list,$(ROOT)/utils/symbols/vst3.exp -o $@

# ---- C++ fake host, talks only through the real VST3 binary interface --------------------------------------------

$(BUILD)/fake_host.o: host/fake_host.cpp host/vst3_fakes.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -Ihost -I$(TRAVESTY) -DDISTRHO_OS_MAC -c $< -o $@

$(BIN)/fake_host: $(BUILD)/fake_host.o | $(BIN)
	$(CXX) $^ -o $@

# --------------------------------------------------------------------------------------------------------------------

test: $(BIN)/fake_host $(BIN)/segmented_on.dylib $(BIN)/segmented_off.dylib
	$(BIN)/fake_host $(BIN)/segmented_on.dylib on
	$(BIN)/fake_host $(BIN)/segmented_off.dylib off

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
