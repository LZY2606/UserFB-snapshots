// Source-tracing example: process a short anti-phase stereo signal and print
// the source weights of one output frame. The function is compiled and run
// by the source trace test suite.
#ifndef SOURCE_TRACE_EXAMPLE_H
#define SOURCE_TRACE_EXAMPLE_H

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "SoundTouch.h"

inline int runSourceTraceExample(soundtouch::SourceRow &captured)
{
    using namespace soundtouch;

    const int channels = 2;
    const unsigned total = 20000;
    const uint64_t firstFrame = 1000;

    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(channels);
    st.setRate(0.9f);
    st.setTempo(1.13f);
    st.setSetting(SETTING_USE_AA_FILTER, 1);
    st.setSetting(SETTING_USE_QUICKSEEK, 0);
    st.enableSourceTrace(firstFrame);

    // Aperiodic anti-phase stereo signal: right channel is the negation of
    // the left one.
    std::vector<float> input(total * channels);
    uint32_t rng = 987654321u;
    for (unsigned i = 0; i < total; ++i)
    {
        rng = rng * 1664525u + 1013904223u;
        float x = 0.3f * std::sin(i * 0.017) +
                  0.15f * (float(int(rng >> 16) - 32768) / 32768.f);
        input[i * 2] = x;
        input[i * 2 + 1] = -x;
    }

    const unsigned block = 137;
    std::vector<float> out(512 * channels);
    std::vector<SourceRow> rows;
    SourceRow target;
    unsigned sent = 0;

    while (sent < total && target.empty())
    {
        unsigned n = block;
        if (n > total - sent) n = total - sent;
        st.putSamples(input.data() + sent * channels, n);
        sent += n;

        unsigned got = st.receiveSamples(out.data(), 512, rows);
        for (unsigned i = 0; i < got && target.empty(); ++i)
        {
            if (!rows[i].empty()) target = rows[i];
        }
    }

    if (target.empty()) return 1;

    captured = target;
    std::printf("EXAMPLE output frame source weights (firstFrame=%llu):\n",
                (unsigned long long)firstFrame);
    for (const SourceWeight &w : target)
    {
        std::printf("  frame=%llu weight=%.8g\n",
                    (unsigned long long)w.frame, w.weight);
    }
    return 0;
}

#endif // SOURCE_TRACE_EXAMPLE_H
