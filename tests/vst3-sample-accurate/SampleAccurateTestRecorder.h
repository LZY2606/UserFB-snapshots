/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2025 Filipe Coelho <falktx@falktx.com>
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with
 * or without fee is hereby granted, provided that the above copyright notice and this
 * permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
 * TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
 * NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifndef SAMPLE_ACCURATE_TEST_RECORDER_H
#define SAMPLE_ACCURATE_TEST_RECORDER_H

#include <cstdint>

/* Shared between the test plugin and the fake host. Kept in the global namespace so the
 * extern "C" accessor has a single, unambiguous type on both sides. */

struct SampleAccurateTestRecorder {
    struct Run {
        uint32_t frames;     // frames passed to this run() call
        uint32_t midiCount;  // MIDI input events delivered to this run() call
        uint32_t firstMidiFrame; // frame of the first MIDI input event, relative to the segment
        uint64_t timeFrame;  // TimePosition::frame as seen by the plugin
        int gain;            // discrete gain used for this segment
        int mute;            // discrete mute state used for this segment
    };

    Run runs[64];
    uint32_t runCount;
    float appliedValues[64];
    uint32_t appliedIndices[64];
    uint32_t appliedCount;

    void clear() noexcept
    {
        runCount = 0;
        appliedCount = 0;
    }
};

#endif // SAMPLE_ACCURATE_TEST_RECORDER_H
