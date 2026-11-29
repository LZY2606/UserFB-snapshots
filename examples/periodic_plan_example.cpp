// Device-free example for PandaResampler::PeriodicPlan.
//
// Builds a short looping waveform, constructs a seamless periodic IIR
// resampling plan and prints a few samples of consecutive output periods to
// demonstrate that the very first output is already the steady, infinitely
// repeating response (no start-up ramp). No audio hardware is touched.
//
// Compile (from the repository root), linking the production library and the
// periodic plan source:
//   c++ -std=c++17 -O2 -Iinclude examples/periodic_plan_example.cpp \
//       include/pandaresampler/pandaresampler.cc task_src/periodic.cc -o periodic_example
//   ./periodic_example
#include "pandaresampler.hh"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

using PandaResampler::PeriodicPlan;
using PandaResampler::Resampler2;

int
main()
{
  // An asymmetric, odd-length source loop (planar, one channel).
  const std::size_t N = 9;
  std::vector<float> loop (N);
  for (std::size_t i = 0; i < N; i++)
    loop[i] = 0.6f * std::sin (6.283185307179586 * i / N)
            + 0.2f * std::sin (2.0 * 6.283185307179586 * i / N + 0.7f);

  std::vector<const float*> source (1, loop.data());

  // 4x upsampling, 96 dB IIR precision. The boundary equations are solved in
  // the constructor, so render() starts at the periodic steady state.
  PeriodicPlan plan (Resampler2::UP, 4, Resampler2::PREC_96DB,
                     1, source.data(), N);

  const std::size_t P = plan.period();   // upsampling: N * ratio = 36
  std::printf ("source loop N=%zu, output period P=%zu\n", N, P);

  std::vector<float> first (P), second (P);
  std::vector<float*> out1 (1, first.data());
  std::vector<float*> out2 (1, second.data());
  plan.render (out1.data(), P);          // period 0, already seamless
  plan.render (out2.data(), P);          // period 1, must equal period 0

  std::printf ("first samples of two consecutive periods (they match):\n");
  for (std::size_t i = 0; i < 8; i++)
    std::printf ("  y[%2zu]=% .6f   y[%2zu+P]=% .6f\n",
                 i, first[i], i, second[i]);

  // seek() lands on the same global sample regardless of absolute position,
  // using integer modular arithmetic (here a position far beyond 2^53).
  const std::uint64_t huge = (std::uint64_t (1) << 54) + 3;
  plan.seek (huge);
  float at_huge;
  std::vector<float*> hp (1, &at_huge);
  plan.render (hp.data(), 1);

  plan.reset();
  plan.seek (huge % P);
  float at_mod;
  std::vector<float*> mp (1, &at_mod);
  plan.render (mp.data(), 1);

  std::printf ("sample at 2^54+3 = %.6f, sample at (2^54+3) mod P = %.6f\n",
               at_huge, at_mod);
  return 0;
}
