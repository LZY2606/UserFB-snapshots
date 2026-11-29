#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s test/feedback.cpp; fi
mkdir -p .task-build
for unit in AudioFFT FFTConvolver TwoStageFFTConvolver Utilities; do
 c++ -std=c++17 -O0 -I. -DAUDIOFFT_OOURA -c "$unit.cpp" -o ".task-build/$unit.o"
done
c++ -std=c++17 -O0 -I. -DAUDIOFFT_OOURA task_support/baseline.cpp .task-build/AudioFFT.o .task-build/FFTConvolver.o .task-build/TwoStageFFTConvolver.o .task-build/Utilities.o -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s FeedbackConvolver.h
test -s FeedbackConvolver.cpp
c++ -std=c++17 -O0 -I. -DAUDIOFFT_OOURA -include FeedbackConvolver.h -c FeedbackConvolver.cpp -o .task-build/FeedbackConvolver.o
c++ -std=c++17 -O0 -I. -DAUDIOFFT_OOURA task_support/api_consumer.cpp .task-build/FeedbackConvolver.o .task-build/AudioFFT.o .task-build/FFTConvolver.o .task-build/TwoStageFFTConvolver.o .task-build/Utilities.o -o .task-build/api-consumer
.task-build/api-consumer
test -s examples/feedback_render.cpp
c++ -std=c++17 -O0 -I. -DAUDIOFFT_OOURA examples/feedback_render.cpp .task-build/FeedbackConvolver.o .task-build/AudioFFT.o .task-build/FFTConvolver.o .task-build/TwoStageFFTConvolver.o .task-build/Utilities.o -o .task-build/example
rm -f .task-build/feedback.f32
.task-build/example .task-build/feedback.f32
test -s .task-build/feedback.f32
c++ -std=c++17 -O0 -I. -DAUDIOFFT_OOURA -x c++ task_support/fresh_output.c -o .task-build/fresh-output
.task-build/fresh-output .task-build/feedback.f32
c++ -std=c++17 -O0 -I. -DAUDIOFFT_OOURA -x c++ -c task_support/driver.c -o .task-build/driver.o
c++ -std=c++17 -O0 -I. -DAUDIOFFT_OOURA test/feedback.cpp .task-build/driver.o .task-build/FeedbackConvolver.o .task-build/AudioFFT.o .task-build/FFTConvolver.o .task-build/TwoStageFFTConvolver.o .task-build/Utilities.o -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in algebra tail updates; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
