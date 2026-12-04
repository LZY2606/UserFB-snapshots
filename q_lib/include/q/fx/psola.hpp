/*=============================================================================
   Copyright (c) 2014-2026 Joel de Guzman. All rights reserved.

   Distributed under the MIT License [ https://opensource.org/licenses/MIT ]
=============================================================================*/
#if !defined(CYCFI_Q_FX_PSOLA_HPP_DECEMBER_5_2026)
#define CYCFI_Q_FX_PSOLA_HPP_DECEMBER_5_2026

#include <q/pitch/bacf_period_detector.hpp>
#include <q/synth/grain.hpp>
#include <q/synth/gen/hann_gen.hpp>
#include <q/utility/fractional_ring_buffer.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace cycfi::q
{
   ////////////////////////////////////////////////////////////////////////////
   // psola_state: the real production state of a psola processor. Every
   // floating point field is finite; fields with no corresponding valid
   // state are zero. Counts are production counters, never derived from
   // frame counts.
   ////////////////////////////////////////////////////////////////////////////
   struct psola_state
   {
      std::uint64_t   input_frames = 0;
      std::uint64_t   output_frames = 0;
      std::uint64_t   accepted_cycles = 0;
      std::uint64_t   spawned_grains = 0;
      std::size_t     active_grains = 0;

      double          source_first = 0.0;
      double          source_second = 0.0;
      double          source_period = 0.0;
      double          target_period = 0.0;
      double          window_sum = 0.0;
   };

   ////////////////////////////////////////////////////////////////////////////
   // psola: pitch-synchronous overlap-add pitch shifter built on the real
   // bacf_period_detector and the rate-1 q::grain tap.
   //
   // The detector confirms pitch cycles (see bacf_period_detector::
   // accepted_cycle). Those confirmed source periods manage a fixed-size
   // PCM history ring. Grains are read from that ring at the original rate
   // (a grain keeps a constant delay, so the buffer's own write motion plays
   // the source verbatim -- no in-grain resampling and no whole-buffer
   // resampling). Grain *spacing* follows the independent target period
   // target_period = source_period / factor, so changing the factor moves
   // the fundamental while leaving the grains' spectral (resonance) content
   // intact.
   //
   // Overlapping grains are overlap-added and normalized by the sum of the
   // actual Hann window weights at each output sample, which stays correct
   // when the overlap count or the grain widths change with the period and
   // factor. Segments with no confirmed periodicity (periodicity below the
   // gate, silence or aperiodic material) take the same fixed-delay dry
   // path; in-flight grains always run to their natural end and are never
   // reset or overwritten.
   //
   // The processor has a fixed latency
   //
   //    latency = 8 * ceil(sample_rate / min_hz)
   //
   // samples. The first `latency` calls return exactly zero; every call
   // consumes one sample and returns one sample, so the stream length is
   // unchanged. All storage is allocated in the constructor and grows only
   // with the frequency range and the latency; processing, set_factor and
   // reset never allocate or release heap memory.
   ////////////////////////////////////////////////////////////////////////////
   class psola
   {
   public:

                              psola(float sample_rate, float min_hz, float max_hz);

      // Pitch factor: the output fundamental is source_frequency * factor.
      // Must be finite and within [0.5, 2]. Invalid arguments throw
      // std::invalid_argument before any state changes.
      void                    set_factor(float factor);

      // Process one sample. A non-finite sample throws
      // std::invalid_argument before any state changes.
      float                   operator()(float sample);

      // Fixed algorithmic delay in samples.
      std::size_t             latency() const noexcept { return _latency; }

      // Clear history, detector state and in-flight grains; keep the sample
      // rate, frequency range and current factor. No allocation.
      void                    reset();

      // Snapshot of the production state.
      psola_state             state() const;

   private:

      using history_buffer = fractional_ring_buffer<
         float, std::vector<float>, float, sample_interpolation::hermite>;

      struct grain_slot
      {
         q::grain<q::hann_gen>      grain{48000.0f};
         q::hann_gen               weight_window{q::duration{1.0f}, 48000.0f};
         bool                       active = false;
      };

      static constexpr float  periodicity_gate = 0.9f;
      static constexpr double mix_slew = 0.02;
      static constexpr std::size_t max_grains = 16;

      float                   _sample_rate;
      float                   _min_hz;
      float                   _max_hz;
      std::size_t             _latency;

      bacf_period_detector    _detector;
      history_buffer          _history;
      std::array<grain_slot, max_grains> _grains;

      float                   _factor = 1.0f;

      std::uint64_t           _input_frames = 0;
      std::uint64_t           _output_frames = 0;
      std::uint64_t           _accepted_cycles = 0;
      std::uint64_t           _spawned_grains = 0;

      double                  _grid_second = 0.0;
      double                  _grid_period = 0.0;
      double                  _source_first = 0.0;
      double                  _source_second = 0.0;
      double                  _source_period = 0.0;
      double                  _target_period = 0.0;
      double                  _window_sum = 0.0;

      double                  _spawn_phase = 0.0;
      double                  _mix = 0.0;
      bool                    _locked = false;
   };
}

#endif
