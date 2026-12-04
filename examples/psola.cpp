/*=============================================================================
   examples/psola.cpp -- PSOLA pitch shifting demo.

   Generates a harmonic-rich tone on the fly (no audio device, no external
   FFT), pitches it with cycfi::q::psola, and writes the result as raw
   little-endian float32 PCM to the path given on the command line.

   Streaming usage / offline compensation (see README "PSOLA"):

       The processor has a fixed latency L = 8 * ceil(sample_rate / min_hz)
       and emits L leading zeros. For an N-frame source track, append L zero
       frames, process all N + L frames, then discard the first L output
       frames and keep the next N frames:

           input  = source(N) + zeros(L)
           output = psola(input)            // N + L frames
           result = output[L .. L + N - 1]  // N frames

   The trailing zeros let the last grains finish inside the history; the
   front trim removes the latency fill and the result keeps the original
   track length.
=============================================================================*/

#include <q/fx/psola.hpp>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace
{
   constexpr float kSampleRate = 48000.0f;
   constexpr float kMinHz = 80.0f;
   constexpr float kMaxHz = 1000.0f;
   constexpr double kDurationSeconds = 3.0;
   constexpr double kFundamentalHz = 220.0;
   constexpr float kShiftFactor = 1.25f; // 220 Hz -> 275 Hz

   // A warm harmonic stack with a slow swell and a tiny vibrato, generated
   // entirely with <cmath>.
   std::vector<float> generateTrack(std::size_t n)
   {
      std::vector<float> x(n);
      constexpr double pi = 3.14159265358979323846;
      for (std::size_t i = 0; i < n; ++i)
      {
         double const t = double(i) / double(kSampleRate);
         double const f = kFundamentalHz;

         // Gentle attack/release envelope so the demo has edges.
         double env = 1.0;
         double const attack = 0.05, release = 0.25;
         if (t < attack) env = t / attack;
         if (t > kDurationSeconds - release)
            env = std::max(0.0, (kDurationSeconds - t) / release);

         // Fundamental-dominant harmonic stack: the BACF detector locks the
         // 220 Hz period and PSOLA moves the whole stack to 275 Hz while
         // the grain reads preserve the spectral envelope.
         double s = 0.0;
         static constexpr double levels[] = {0.70, 0.22, 0.14, 0.08, 0.05, 0.03};
         for (std::size_t h = 0; h < sizeof(levels) / sizeof(levels[0]); ++h)
         {
            double const harmonic = double(h + 1);
            s += levels[h] * std::sin(2.0 * pi * f * harmonic * t);
         }
         x[i] = static_cast<float>(0.40 * env * s);
      }
      return x;
   }

   bool writeF32Pcm(std::string const& path, std::vector<float> const& pcm)
   {
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      if (!out) return false;
      out.write(reinterpret_cast<char const*>(pcm.data()),
                static_cast<std::streamsize>(pcm.size() * sizeof(float)));
      return static_cast<bool>(out);
   }
}

int main(int argc, char** argv)
{
   if (argc != 2)
   {
      std::cerr << "usage: " << (argc > 0 ? argv[0] : "example")
                << " <output-f32-pcm-path>\n";
      return 2;
   }
   std::string const outPath = argv[1];

   cycfi::q::psola pitch(kSampleRate, kMinHz, kMaxHz);
   pitch.set_factor(kShiftFactor);

   std::size_t const sourceFrames =
      static_cast<std::size_t>(kDurationSeconds * double(kSampleRate));
   std::size_t const latency = pitch.latency(); // 4800 at (48k, 80 Hz)

   std::vector<float> source = generateTrack(sourceFrames);

   // Pad the end with latency zeros so in-flight grains can complete.
   std::vector<float> padded;
   padded.reserve(sourceFrames + latency);
   padded.insert(padded.end(), source.begin(), source.end());
   padded.insert(padded.end(), latency, 0.0f);

   // Stream through the processor one sample at a time (chunking does not
   // matter: the API is sample-by-sample state).
   std::vector<float> rendered(padded.size(), 0.0f);
   for (std::size_t i = 0; i < padded.size(); ++i)
      rendered[i] = pitch(padded[i]);

   // Drop the leading latency fill and keep exactly the source length.
   std::vector<float> result(sourceFrames);
   for (std::size_t i = 0; i < sourceFrames; ++i)
      result[i] = rendered[latency + i];

   // Sanity: the artifact must be non-empty and entirely finite.
   double energy = 0.0;
   for (float v : result)
   {
      if (!std::isfinite(v))
      {
         std::cerr << "example: non-finite sample produced\n";
         return 3;
      }
      energy += double(v) * double(v);
   }
   if (result.empty() || !(energy > 0.0))
   {
      std::cerr << "example: empty or silent result\n";
      return 4;
   }

   if (!writeF32Pcm(outPath, result))
   {
      std::cerr << "example: cannot write " << outPath << "\n";
      return 5;
   }

   auto st = pitch.state();
   std::cout << "PSOLA_EXAMPLE_OK path=" << outPath
             << " frames=" << result.size()
             << " latency=" << latency
             << " factor=" << kShiftFactor
             << " input_frames=" << st.input_frames
             << " accepted_cycles=" << st.accepted_cycles
             << " spawned_grains=" << st.spawned_grains
             << " source_period=" << st.source_period
             << " target_period=" << st.target_period
             << " energy=" << energy << '\n';
   return 0;
}
