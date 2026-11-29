#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/opl_contract.cpp; fi
mkdir -p .task-build
cmake -S . -B .task-build/lib -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_BUILD_TYPE=Release -DlibADLMIDI_STATIC=ON -DlibADLMIDI_SHARED=OFF -DWITH_UNIT_TESTS=OFF -DWITH_MIDI_SEQUENCER=OFF -DUSE_DOSBOX_EMULATOR=ON -DUSE_NUKED_EMULATOR=OFF -DUSE_OPAL_EMULATOR=OFF -DUSE_JAVA_EMULATOR=OFF -DUSE_ESFMU_EMULATOR=OFF -DUSE_MAME_EMULATOR=OFF -DUSE_YMFM_EMULATOR=OFF -DUSE_NUKED_OPL2_LLE_EMULATOR=OFF -DUSE_NUKED_OPL3_LLE_EMULATOR=OFF -DUSE_HW_SERIAL=OFF -DWITH_HQ_RESAMPLER=OFF -DBUILD_NO_GREY_BANKS=ON
cmake --build .task-build/lib --target ADLMIDI_static --clean-first -j 2
c++ -std=c++17 -I. -Iinclude -Itask_support task_support/baseline.cpp .task-build/lib/libADLMIDI.a -o .task-build/baseline
echo PRODUCTION_BUILD_OK
if [[ $mode == target ]]; then
  test -s tests/opl_reference.hpp
test -s tests/opl_reference.cpp
c++ -std=c++17 -I. -Iinclude -include tests/opl_reference.hpp -c tests/opl_reference.cpp -o .task-build/reference.o
c++ -std=c++17 -x c++ -I. -c task_support/driver.c -o .task-build/driver.o
c++ -std=c++17 -I. -Iinclude -include tests/opl_reference.hpp tests/opl_contract.cpp .task-build/reference.o .task-build/driver.o .task-build/lib/libADLMIDI.a -o .task-build/target
echo TARGET_BUILD_OK
test -s examples/opl_quantization.cpp
c++ -std=c++17 -I. -Iinclude -Itask_support examples/opl_quantization.cpp .task-build/lib/libADLMIDI.a -o .task-build/example
rm -f .task-build/opl_quantization.f32
.task-build/example .task-build/opl_quantization.f32
if ! test -s .task-build/opl_quantization.f32; then echo EXAMPLE_OUTPUT_MISSING >&2; exit 35; fi
c++ -std=c++17 task_support/check_artifact.cpp -o .task-build/artifact_check
.task-build/artifact_check .task-build/opl_quantization.f32
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in operators topology render; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
