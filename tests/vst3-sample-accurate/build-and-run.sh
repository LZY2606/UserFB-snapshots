#!/bin/sh
# Build and run the fake-host VST3 sample-accurate parameter automation test.
#
# Uses only the project's own VST3 headers (distrho/src/travesty), the C++ standard
# library, and the real exported VST3 processor interface. No commercial host, no
# audio device, no GUI, no third-party dependency.

set -e

DPF_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
OUT_DIR="${TMPDIR:-/tmp}/dpf-vst3-sample-accurate"
CXX="${CXX:-c++}"
CC_FLAGS="-std=c++11 -O1 -g -Wall -Wextra -Wno-unused-parameter"

mkdir -p "$OUT_DIR"

INCLUDES="-I$DPF_DIR/distrho -I$DPF_DIR/distrho/src -I$DPF_DIR/tests/vst3-sample-accurate"

echo "Compiling plugin DSP unit"
$CXX $CC_FLAGS $INCLUDES \
    -c "$DPF_DIR/tests/vst3-sample-accurate/SampleAccurateTestPlugin.cpp" \
    -o "$OUT_DIR/SampleAccurateTestPlugin.o"

echo "Compiling VST3 wrapper (real DistrhoPluginMain.cpp, VST3 target)"
$CXX $CC_FLAGS $INCLUDES -DDISTRHO_PLUGIN_TARGET_VST3 \
    -c "$DPF_DIR/distrho/DistrhoPluginMain.cpp" \
    -o "$OUT_DIR/DistrhoPluginMain_VST3.o"

echo "Compiling fake host test"
$CXX $CC_FLAGS $INCLUDES \
    -c "$DPF_DIR/tests/vst3-sample-accurate/FakeHostTest.cpp" \
    -o "$OUT_DIR/FakeHostTest.o"

echo "Linking"
$CXX "$OUT_DIR/SampleAccurateTestPlugin.o" \
     "$OUT_DIR/DistrhoPluginMain_VST3.o" \
     "$OUT_DIR/FakeHostTest.o" \
     -o "$OUT_DIR/vst3-sample-accurate-test"

echo "Running"
"$OUT_DIR/vst3-sample-accurate-test"
