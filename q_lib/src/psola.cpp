/*=============================================================================
   Copyright (c) 2014-2026 Joel de Guzman. All rights reserved.

   Distributed under the MIT License [ https://opensource.org/licenses/MIT ]
=============================================================================*/
#include <q/fx/psola.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace cycfi::q
{
   namespace
   {
      // Validate the construction configuration and return the fixed
      // latency 8 * ceil(sample_rate / min_hz). Called from the constructor
      // initializer list before any detector/history member is built, so an
      // illegal configuration throws before the object (and its state)
      // exists.
      std::size_t latency_for(float sample_rate, float min_hz, float max_hz)
      {
         if (!std::isfinite(sample_rate) || sample_rate <= 0.0f ||
             !std::isfinite(min_hz) || min_hz <= 0.0f ||
             !std::isfinite(max_hz) || max_hz <= min_hz)
         {
            throw std::invalid_argument(
               "psola: invalid sample_rate/min_hz/max_hz configuration");
         }

         double const max_period =
            std::ceil(static_cast<double>(sample_rate) /
                      static_cast<double>(min_hz));
         if (!std::isfinite(max_period) || max_period <= 0.0)
            throw std::invalid_argument("psola: invalid frequency range");

         return static_cast<std::size_t>(8.0 * max_period);
      }

      // History capacity (power of two for the ring mask). It must cover the
      // fixed latency tap plus every grain anchor delay: a grain's delay is
      // bounded by latency + a little over one maximum source period.
      std::size_t history_capacity(float sample_rate, float min_hz)
      {
         double const max_period =
            std::ceil(static_cast<double>(sample_rate) /
                      static_cast<double>(min_hz));
         std::size_t const needed =
            static_cast<std::size_t>(8.0 * max_period + 4.0 * max_period + 64.0);
         std::size_t capacity = 1;
         while (capacity < needed)
            capacity <<= 1;
         return capacity;
      }
   }

   psola::psola(float sample_rate, float min_hz, float max_hz)
    : _sample_rate(sample_rate)
    , _min_hz(min_hz)
    , _max_hz(max_hz)
    , _latency(latency_for(sample_rate, min_hz, max_hz))
    , _detector(
         q::frequency{min_hz}
       , q::frequency{max_hz}
       , sample_rate
       , q::dB(-30))
    , _history(history_capacity(sample_rate, min_hz))
    , _grains{}
   {}

   void psola::set_factor(float factor)
   {
      if (!std::isfinite(factor) || factor < 0.5f || factor > 2.0f)
         throw std::invalid_argument(
            "psola::set_factor: factor must be finite and within [0.5, 2]");

      // Validate before touching the active factor/state.
      _factor = factor;
      if (_source_period > 0.0)
         _target_period = _source_period / static_cast<double>(_factor);
   }

   float psola::operator()(float sample)
   {
      if (!std::isfinite(sample))
         throw std::invalid_argument("psola: non-finite input sample");

      ++_input_frames;
      std::size_t const frame = static_cast<std::size_t>(_input_frames - 1);

      // Real BACF cycle detection on the incoming PCM. The detector keeps
      // its own absolute sample count and the winning candidate's absolute
      // edge positions.
      bool const analysis_ready = _detector(sample);
      if (analysis_ready)
      {
         auto const cycle = _detector.accepted_cycle();
         float const periodicity = _detector.fundamental()._periodicity;
         if (cycle.valid &&
             periodicity >= periodicity_gate &&
             cycle.period > 0.0 &&
             std::isfinite(cycle.first) &&
             std::isfinite(cycle.second) &&
             std::isfinite(cycle.period))
         {
            _source_first = cycle.first;
            _source_second = cycle.second;
            _source_period = cycle.period;
            _target_period = cycle.period / static_cast<double>(_factor);

            // The confirmed winning edge pair defines the pitch-marker grid
            // (spacing is the harmonic-corrected source period).
            _grid_second = cycle.second;
            _grid_period = cycle.period;
            _locked = true;
            ++_accepted_cycles;
         }
      }

      // Record the original PCM history for the rate-1 grain taps.
      _history.push(sample);
      ++_output_frames;

      // The first `latency` frames are the fixed delay fill: silence out.
      if (frame < _latency)
         return 0.0f;

      double overlap_sum = 0.0;
      double weight_sum = 0.0;

      // Schedule new grains on the independent target-period grid. The
      // phase accumulator is never reset by factor or period changes, so
      // the spawn rhythm stays continuous; only the next spacing changes.
      if (_locked && _grid_period > 0.0)
      {
         double const target_period =
            _grid_period / static_cast<double>(_factor);

         _spawn_phase += 1.0;
         if (_spawn_phase >= target_period)
         {
            _spawn_phase -= target_period;

            std::size_t slot = _grains.size();
            for (std::size_t k = 0; k != _grains.size(); ++k)
            {
               if (!_grains[k].active)
               {
                  slot = k;
                  break;
               }
            }

            if (slot != _grains.size())
            {
               // Grain length tracks the source cycle but stays within one
               // to two source periods. With W = clamp(2*Q, P, 2*P) the
               // Hann windows sit on a healthy overlap for every factor in
               // [0.5, 2] instead of assuming exactly two equal grains.
               double const width_samples =
                  std::clamp(2.0 * target_period, _grid_period,
                             2.0 * _grid_period);
               std::size_t const width = static_cast<std::size_t>(
                  std::max<long>(16, std::lround(width_samples)));

               // The output frame `frame` represents source time frame -
               // latency on the original axis. Snap the grain's window
               // centre to the nearest confirmed cycle marker and shift by
               // a quarter period so the Hann peak (window centre) meets
               // the cycle's waveform peak after the detected rising edge.
               double const delayed_time =
                  static_cast<double>(frame) - static_cast<double>(_latency);
               long const marker_index = std::llround(
                  (delayed_time - _grid_second) / _grid_period);
               double const centre =
                  _grid_second +
                  static_cast<double>(marker_index) * _grid_period +
                  _grid_period * 0.25;

               // The grain's first read is at the window start; its fixed
               // delay relative to the newest history sample places that
               // read at `centre - width/2`. The delay stays constant for
               // the grain's life, so the source is read at step 1.
               double const first_read =
                  centre - static_cast<double>(width) * 0.5;
               float const delay =
                  static_cast<float>(static_cast<double>(frame) - first_read);

               grain_slot& gs = _grains[slot];
               gs.grain.spawn(delay, width);
               gs.weight_window.config(
                  q::duration{
                     static_cast<float>(static_cast<double>(width) /
                                        static_cast<double>(_sample_rate))},
                  _sample_rate, true);
               gs.active = true;
               ++_spawned_grains;
            }
         }
      }

      // Advance every live grain exactly once per pushed sample and collect
      // the actual window weights for normalization. Finished grains retire
      // themselves; no live grain is ever killed by a schedule change.
      for (grain_slot& gs : _grains)
      {
         if (!gs.active)
            continue;

         float const weight = gs.weight_window();
         float const windowed = gs.grain(_history);
         overlap_sum += static_cast<double>(windowed);
         weight_sum += static_cast<double>(weight);

         if (!gs.grain.active())
            gs.active = false;
      }
      _window_sum = weight_sum;

      // Crossfade between the normalized PSOLA overlap-add and the fixed
      // delay dry path when periodicity is unavailable. The slew avoids
      // phase jumps at lock transitions; in steady periodic material the
      // mix is effectively one.
      double const target_mix = _locked ? 1.0 : 0.0;
      _mix += (target_mix - _mix) * mix_slew;

      double const psola_output =
         weight_sum > 1e-12 ? overlap_sum / weight_sum : 0.0;

      // Integer latency index through the hermite policy returns the exact
      // delayed sample at an integer tap.
      float const dry = _history[static_cast<float>(_latency)];

      double output =
         _mix * psola_output + (1.0 - _mix) * static_cast<double>(dry);
      if (!std::isfinite(output))
         output = 0.0;
      return static_cast<float>(output);
   }

   void psola::reset()
   {
      // Retire all in-flight grains without touching their reads mid-life;
      // a respawn reconfigures the slot fully.
      for (grain_slot& gs : _grains)
         gs.active = false;

      _history.clear();
      _detector.reset();

      // Keep _sample_rate/_min_hz/_max_hz/_latency and _factor.
      _input_frames = 0;
      _output_frames = 0;
      _accepted_cycles = 0;
      _spawned_grains = 0;

      _grid_second = 0.0;
      _grid_period = 0.0;
      _source_first = 0.0;
      _source_second = 0.0;
      _source_period = 0.0;
      _target_period = 0.0;
      _window_sum = 0.0;

      _spawn_phase = 0.0;
      _mix = 0.0;
      _locked = false;
   }

   psola_state psola::state() const
   {
      psola_state s;
      s.input_frames = _input_frames;
      s.output_frames = _output_frames;
      s.accepted_cycles = _accepted_cycles;
      s.spawned_grains = _spawned_grains;

      std::size_t active = 0;
      for (grain_slot const& gs : _grains)
      {
         if (gs.active)
            ++active;
      }
      s.active_grains = active;

      s.source_first = _source_first;
      s.source_second = _source_second;
      s.source_period = _source_period;
      s.target_period = _target_period;
      s.window_sum = _window_sum;
      return s;
   }
}
