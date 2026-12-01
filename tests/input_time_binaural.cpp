/*############################################################################*/
/*#                                                                          #*/
/*#  Tests for the input-time filter bank mode of AmbisonicBinauralizer.     #*/
/*#  Three groups: kernels (numerical convolution), timeline (events,        #*/
/*#  fades, slot pool) and pipeline (real binauralizer, chunking, drains).   #*/
/*#                                                                          #*/
/*############################################################################*/

#include "task_support/check.h"

#include "AmbisonicBinauralizer.h"
#include "BFormat.h"
#include "InputTimeConvolver.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

namespace {

    using spaudio::FilterBank;
    using spaudio::InputTimeConvolver;

    // ---------------------------------------------------------------------
    // Deterministic random data and comparison helpers
    // ---------------------------------------------------------------------

    struct Lcg
    {
        unsigned state = 0x12345678u;
        float next()
        {
            state = state * 1664525u + 1013904223u;
            // Map to [-1, 1).
            return static_cast<float>(static_cast<int>(state >> 1))
                / static_cast<float>(0x7fffffff);
        }
    };

    bool close(float a, float b)
    {
        const float tol = 2e-5f + 2e-4f * std::max(std::fabs(a), std::fabs(b));
        return std::fabs(a - b) <= tol;
    }

    // TASK_CHECK only returns from the case function; data-returning helpers
    // hand back empty output on failure, which fails every size comparison.
#define BAIL(x) do { if (!(x)) return std::vector<std::vector<float>>(2); } while (0)

    bool closeVectors(const std::vector<float>& a, const std::vector<float>& b)
    {
        if (a.size() != b.size())
            return false;
        for (std::size_t i = 0; i < a.size(); ++i)
        {
            if (!close(a[i], b[i]))
                return false;
        }
        return true;
    }

    FilterBank makeBank(unsigned channels,
        unsigned maxTaps,
        Lcg& rng,
        float density,
        bool allowEmpty)
    {
        FilterBank bank(2u * channels);
        for (unsigned e = 0; e < 2; ++e)
        {
            for (unsigned c = 0; c < channels; ++c)
            {
                const unsigned idx = e * channels + c;
                if (allowEmpty && rng.next() < -0.9f)
                    continue; // leave an occasional silent kernel
                const unsigned len = 1u + static_cast<unsigned>(
                    (rng.next() * 0.5f + 0.5f) * (maxTaps - 1));
                bank[idx].resize(len);
                for (unsigned t = 0; t < len; ++t)
                    bank[idx][t] = rng.next() < density ? rng.next() : 0.f;
            }
        }
        return bank;
    }

    FilterBank copyBank(const FilterBank& b)
    {
        FilterBank out(b.size());
        for (std::size_t i = 0; i < b.size(); ++i)
            out[i] = b[i];
        return out;
    }

    struct RefEvent
    {
        std::uint64_t at;
        unsigned fade;
        FilterBank bank;
    };

    struct Stream
    {
        unsigned channels;
        std::vector<std::vector<float>> input; // [channel][frame]
        std::vector<RefEvent> events;
        FilterBank initial;
    };

    // Effective (possibly blended) response weights at input sample k.
    void refWeights(const Stream& stream,
        std::uint64_t k,
        const FilterBank*& oldBank,
        float& oldWeight,
        const FilterBank*& newBank,
        float& newWeight)
    {
        oldBank = &stream.initial;
        oldWeight = 1.f;
        newBank = nullptr;
        newWeight = 0.f;
        for (std::size_t i = 0; i < stream.events.size(); ++i)
        {
            const RefEvent& ev = stream.events[i];
            if (ev.at > k)
                break;
            if (ev.fade > 0 && k < ev.at + ev.fade)
            {
                const float alpha =
                    static_cast<float>(k - ev.at + 1) / static_cast<float>(ev.fade);
                oldBank = (i == 0) ? &stream.initial : &stream.events[i - 1].bank;
                oldWeight = 1.f - alpha;
                newBank = &ev.bank;
                newWeight = alpha;
            }
            else
            {
                oldBank = &ev.bank;
                oldWeight = 1.f;
                newBank = nullptr;
                newWeight = 0.f;
            }
        }
    }

    // Straight time-domain reference: y[e,n] = sum over input samples of the
    // bank (or bank blend) bound to that exact input sample.
    std::vector<std::vector<float>> referenceOutput(const Stream& stream,
        unsigned maxTaps)
    {
        const std::size_t frames = stream.input.empty() ? 0 : stream.input[0].size();
        std::vector<std::vector<float>> y(2,
            std::vector<float>(frames + maxTaps - 1, 0.f));
        for (std::size_t k = 0; k < frames; ++k)
        {
            const FilterBank* oldBank;
            const FilterBank* newBank;
            float oldWeight, newWeight;
            refWeights(stream, static_cast<std::uint64_t>(k),
                oldBank, oldWeight, newBank, newWeight);
            for (unsigned c = 0; c < stream.channels; ++c)
            {
                const float x = stream.input[c][k];
                if (x == 0.f)
                    continue;
                for (unsigned e = 0; e < 2; ++e)
                {
                    const auto& oldKernel = (*oldBank)[e * stream.channels + c];
                    for (std::size_t t = 0; t < oldKernel.size(); ++t)
                        y[e][k + t] += x * oldWeight * oldKernel[t];
                    if (newBank != nullptr && newWeight != 0.f)
                    {
                        const auto& newKernel = (*newBank)[e * stream.channels + c];
                        for (std::size_t t = 0; t < newKernel.size(); ++t)
                            y[e][k + t] += x * newWeight * newKernel[t];
                    }
                }
            }
        }
        return y;
    }

    // Feed a configured convolver with a given chunk pattern, queueing events
    // strictly between Process() calls, then drain it.
    std::vector<std::vector<float>> runConvolver(InputTimeConvolver& conv,
        const Stream& stream,
        const std::vector<unsigned>& chunks,
        unsigned blockSize,
        const std::vector<unsigned>& drainCaps,
        bool queueEvents = true)
    {
        const std::size_t frames = stream.input.empty() ? 0 : stream.input[0].size();
        std::vector<const float*> input(stream.channels);
        std::vector<std::vector<float>> out(2);
        std::size_t pos = 0;
        std::size_t nextEvent = 0;
        unsigned chunkIndex = 0;
        while (pos < frames)
        {
            unsigned n = chunks[chunkIndex % chunks.size()];
            if (n > blockSize)
                n = blockSize;
            if (static_cast<std::size_t>(n) > frames - pos)
                n = static_cast<unsigned>(frames - pos);
            if (queueEvents)
            {
                while (nextEvent < stream.events.size()
                    && stream.events[nextEvent].at < pos + n)
                {
                    const RefEvent& ev = stream.events[nextEvent];
                    BAIL(conv.QueueInputTime(ev.at, ev.fade, ev.bank));
                    ++nextEvent;
                }
            }
            for (unsigned c = 0; c < stream.channels; ++c)
                input[c] = stream.input[c].data() + pos;
            std::vector<float> left(n), right(n);
            float* dst[2] = { left.data(), right.data() };
            BAIL(conv.Process(input.data(), dst, n));
            out[0].insert(out[0].end(), left.begin(), left.end());
            out[1].insert(out[1].end(), right.begin(), right.end());
            pos += n;
            ++chunkIndex;
        }
        std::size_t capIndex = 0;
        for (;;)
        {
            const std::size_t cap = drainCaps[capIndex % drainCaps.size()];
            ++capIndex;
            std::vector<float> left(cap), right(cap);
            float* dst[2] = { left.data(), right.data() };
            const std::size_t got = conv.DrainInputTime(dst, cap);
            if (got == 0)
                break;
            out[0].insert(out[0].end(), left.begin(), left.begin() + got);
            out[1].insert(out[1].end(), right.begin(), right.begin() + got);
        }
        return out;
    }

    std::vector<std::vector<float>> expectedDelayed(const Stream& stream,
        unsigned blockSize,
        unsigned maxTaps)
    {
        std::vector<std::vector<float>> y = referenceOutput(stream, maxTaps);
        std::vector<std::vector<float>> z(2);
        for (unsigned e = 0; e < 2; ++e)
        {
            z[e].assign(blockSize, 0.f);
            z[e].insert(z[e].end(), y[e].begin(), y[e].end());
        }
        return z;
    }

    Stream makeStream(unsigned channels,
        unsigned frames,
        unsigned maxTaps,
        Lcg& rng,
        float density = 0.6f)
    {
        Stream stream;
        stream.channels = channels;
        stream.input.assign(channels, std::vector<float>(frames));
        for (unsigned c = 0; c < channels; ++c)
            for (unsigned n = 0; n < frames; ++n)
                stream.input[c][n] = rng.next() < density ? rng.next() : 0.f;
        stream.initial = makeBank(channels, maxTaps, rng, density, false);
        return stream;
    }

    // ---------------------------------------------------------------------
    // kernels group: numerical correctness of the partitioned convolution
    // ---------------------------------------------------------------------

    int kernelsAsymmetric()
    {
        Lcg rng;
        const unsigned C = 4, B = 32, K = 30, N = 5 * B;
        Stream stream = makeStream(C, N, K, rng);
        // Deliberately different left/right responses with cross-channel taps.
        stream.initial[0][0] = 0.8f;
        stream.initial[C][0] = -0.6f;
        stream.initial[2][7] = 0.45f;
        stream.initial[C + 3][11] = -0.4f;

        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(1, B, K, stream.initial));
        TASK_CHECK(conv.InputTimeLatency() == B);
        auto got = runConvolver(conv, stream, { B }, B, { 100000 });
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(got[0].size() == want[0].size());
        TASK_CHECK(closeVectors(got[0], want[0]));
        TASK_CHECK(closeVectors(got[1], want[1]));
        return 0;
    }

    int kernelsLongSparse()
    {
        Lcg rng;
        const unsigned C = 9, B = 64, K = 400, N = 4 * B; // 7 partitions
        Stream stream = makeStream(C, N, K, rng, 0.15f);
        // Taps near both ends of every kernel exercise all partitions.
        for (unsigned k = 0; k < 2 * C; ++k)
        {
            stream.initial[k].assign(K, 0.f);
            stream.initial[k][0] = rng.next();
            stream.initial[k][K - 1] = rng.next();
            stream.initial[k][3 * B + 5] = rng.next();
        }
        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(2, B, K, stream.initial));
        auto got = runConvolver(conv, stream, { 17 }, B, { 3, 100000 });
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(got[0].size() == want[0].size());
        TASK_CHECK(closeVectors(got[0], want[0]));
        TASK_CHECK(closeVectors(got[1], want[1]));
        return 0;
    }

    int kernelsLongDense()
    {
        Lcg rng;
        const unsigned C = 16, B = 32, K = 257, N = 6 * B; // 9 partitions
        Stream stream = makeStream(C, N, K, rng, 0.9f);
        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(3, B, K, stream.initial));
        auto got = runConvolver(conv, stream, { 1, 3, 17, B }, B, { 1, 7, 100000 });
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(got[0].size() == want[0].size());
        TASK_CHECK(closeVectors(got[0], want[0]));
        TASK_CHECK(closeVectors(got[1], want[1]));
        return 0;
    }

    int kernelsSilent()
    {
        Lcg rng;
        const unsigned C = 4, B = 128, K = 64, N = 2 * B;
        Stream stream = makeStream(C, N, K, rng);

        // Fully silent initial bank: the first stretch must be exactly zero.
        FilterBank silence(2 * C);
        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(1, B, K, silence));
        FilterBank loud = makeBank(C, K, rng, 0.8f, false);
        stream.initial = silence; // reference must use the same initial bank
        stream.events.push_back(RefEvent{ B + 30, 0, copyBank(loud) });
        auto got = runConvolver(conv, stream, { B }, B, { 5, 100000 });
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(got[0].size() == want[0].size());
        TASK_CHECK(closeVectors(got[0], want[0]));
        TASK_CHECK(closeVectors(got[1], want[1]));
        for (unsigned n = 0; n < B + 30; ++n)
        {
            TASK_CHECK(got[0][n] == 0.f);
            TASK_CHECK(got[1][n] == 0.f);
        }

        // Partially silent bank: some empty kernels mixed with live ones.
        FilterBank mixed(2 * C);
        mixed[0] = loud[0];            // only W -> left survives
        InputTimeConvolver conv2;
        TASK_CHECK(conv2.ConfigureInputTime(1, B, K, mixed));
        Stream stream2 = makeStream(C, N, K, rng);
        stream2.initial = mixed;
        auto got2 = runConvolver(conv2, stream2, { 33 }, B, { 100000 });
        auto want2 = expectedDelayed(stream2, B, K);
        TASK_CHECK(closeVectors(got2[0], want2[0]));
        TASK_CHECK(closeVectors(got2[1], want2[1]));
        return 0;
    }

    int kernelsSingleTapAndMaxPartition()
    {
        Lcg rng;
        const unsigned C = 4, B = 512, K = 1, N = B + 37;
        Stream stream = makeStream(C, N, K, rng);
        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(1, B, K, stream.initial));
        auto got = runConvolver(conv, stream, { 1, 3, 17, B }, B, { 100000 });
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(got[0].size() == N + B + K - 1);
        TASK_CHECK(closeVectors(got[0], want[0]));
        TASK_CHECK(closeVectors(got[1], want[1]));
        return 0;
    }

    int kernelsValidation()
    {
        Lcg rng;
        const unsigned C = 4, B = 64, K = 100;
        FilterBank ok = makeBank(C, K, rng, 0.5f, false);
        InputTimeConvolver conv;
        TASK_CHECK(!conv.ConfigureInputTime(0, B, K, ok));
        TASK_CHECK(!conv.ConfigureInputTime(4, B, K, ok));
        TASK_CHECK(!conv.ConfigureInputTime(1, 31, K, ok));
        TASK_CHECK(!conv.ConfigureInputTime(1, 33, K, ok));
        TASK_CHECK(!conv.ConfigureInputTime(1, 1024, K, ok));
        TASK_CHECK(!conv.ConfigureInputTime(1, B, 0, ok));
        TASK_CHECK(!conv.ConfigureInputTime(1, B, 8193, ok));

        FilterBank wrong(2 * C + 1);
        TASK_CHECK(!conv.ConfigureInputTime(1, B, K, wrong));
        FilterBank longKernel = copyBank(ok);
        longKernel[0].resize(K + 1, 0.f);
        TASK_CHECK(!conv.ConfigureInputTime(1, B, K, longKernel));
        FilterBank nanBank = copyBank(ok);
        nanBank[1][0] = std::nanf("");
        TASK_CHECK(!conv.ConfigureInputTime(1, B, K, nanBank));
        FilterBank infBank = copyBank(ok);
        infBank[2][0] = std::numeric_limits<float>::infinity();
        TASK_CHECK(!conv.ConfigureInputTime(1, B, K, infBank));

        // A rejected configuration must not destroy a previously valid one.
        TASK_CHECK(conv.ConfigureInputTime(1, B, K, ok));
        TASK_CHECK(!conv.ConfigureInputTime(3, B, K, wrong));
        Stream stream = makeStream(C, 3 * B, K, rng);
        stream.initial = ok; // the live convolver was configured with ok
        auto got = runConvolver(conv, stream, { B }, B, { 100000 });
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(closeVectors(got[0], want[0]));
        return 0;
    }

    // ---------------------------------------------------------------------
    // timeline group: fades, generations, slot pool and the pulse example
    // ---------------------------------------------------------------------

    int timelinePulseCounterexample()
    {
        // A single pulse one frame before an F=0 switch must keep the old
        // bank's echo at tap 3; an output-time crossfade would lose it.
        const unsigned C = 4, B = 32, K = 10;
        Stream stream;
        stream.channels = C;
        stream.input.assign(C, std::vector<float>(4 * B, 0.f));
        stream.initial = FilterBank(2 * C);
        stream.initial[0].assign(K, 0.f);
        stream.initial[0][3] = 0.7f; // old bank: echo on the third tap
        FilterBank next = FilterBank(2 * C);
        next[0].assign(K, 0.f);
        next[0][0] = 0.3f;          // new bank: direct sound only
        const std::uint64_t at = 50;
        stream.events.push_back(RefEvent{ at, 0, copyBank(next) });
        stream.input[0][at - 1] = 1.f; // pulse before the switch
        stream.input[0][at] = 1.f;     // pulse after the switch

        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(1, B, K, stream.initial));
        auto got = runConvolver(conv, stream, { 1, 3, 17, B }, B, { 100000 });
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(closeVectors(got[0], want[0]));
        // Old echo survives at output index (49 + 3) + B delay.
        TASK_CHECK(std::fabs(got[0][at - 1 + 3 + B] - 0.7f) < 1e-6f);
        // The post-switch pulse only carries the new direct response.
        TASK_CHECK(std::fabs(got[0][at + B] - 0.3f) < 1e-6f);
        TASK_CHECK(std::fabs(got[0][at + 3 + B]) < 1e-6f);
        return 0;
    }

    int timelineFades()
    {
        Lcg rng;
        const unsigned C = 4, B = 64, K = 150, N = 10 * B;
        struct Case { std::uint64_t at; unsigned fade; };
        const Case cases[] = {
            { 37, 0 },     // F=0 in the middle of a partition
            { 100, 1 },    // F=1 in the middle of a partition
            { 200, B },    // F=B straddling a partition boundary
            { 4 * B, 0 },  // F=0 exactly on a partition boundary
            { 6 * B + 9, B / 2 }
        };
        for (const Case& tc : cases)
        {
            Stream stream = makeStream(C, N, K, rng);
            stream.events.push_back(
                RefEvent{ tc.at, tc.fade, makeBank(C, K, rng, 0.7f, false) });
            InputTimeConvolver conv;
            TASK_CHECK(conv.ConfigureInputTime(1, B, K, stream.initial));
            auto got = runConvolver(conv, stream, { 1, 3, 17, B }, B, { 2, 100000 });
            auto want = expectedDelayed(stream, B, K);
            TASK_CHECK(got[0].size() == want[0].size());
            TASK_CHECK(closeVectors(got[0], want[0]));
            TASK_CHECK(closeVectors(got[1], want[1]));
        }
        return 0;
    }

    int timelineFourGenerations()
    {
        Lcg rng;
        const unsigned C = 9, B = 64, K = 5 * B, N = 14 * B;
        Stream stream = makeStream(C, N, K, rng, 0.4f);
        // Four switches, each inside the previous bank's still-ringing tail.
        for (unsigned g = 1; g <= 4; ++g)
        {
            stream.events.push_back(RefEvent{
                static_cast<std::uint64_t>(2 * g * B),
                g == 2 ? B : 7,
                makeBank(C, K, rng, 0.5f, false) });
        }
        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(2, B, K, stream.initial));
        auto got = runConvolver(conv, stream, { 3, 17, B }, B, { 1, 100000 });
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(got[0].size() == want[0].size());
        TASK_CHECK(closeVectors(got[0], want[0]));
        TASK_CHECK(closeVectors(got[1], want[1]));
        return 0;
    }

    int timelineSlotPool()
    {
        Lcg rng;
        const unsigned C = 4, B = 64, K = 300, N = 16 * B; // P = 5
        Stream stream = makeStream(C, N, K, rng, 0.3f);
        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(1, B, K, stream.initial));

        FilterBank rejected = makeBank(C, K, rng, 0.5f, false);
        // Initial bank plus seven events fill all eight slots.
        for (unsigned g = 1; g <= 7; ++g)
        {
            FilterBank bank = makeBank(C, K, rng, 0.5f, false);
            stream.events.push_back(RefEvent{
                static_cast<std::uint64_t>(2 * g * B), 0, copyBank(bank) });
            TASK_CHECK(conv.QueueInputTime(
                static_cast<std::uint64_t>(2 * g * B), 0, bank));
        }
        TASK_CHECK(!conv.QueueInputTime(16ull * B, 0, rejected));

        // The rejected event must not have changed the audio.
        auto got = runConvolver(conv, stream, { B }, B, { 100000 }, false);
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(got[0].size() == want[0].size());
        TASK_CHECK(closeVectors(got[0], want[0]));

        // After the early tails retire the slots must be reusable.
        InputTimeConvolver conv2;
        TASK_CHECK(conv2.ConfigureInputTime(1, B, K, stream.initial));
        std::vector<std::vector<float>> input(C, std::vector<float>(B));
        std::vector<const float*> inPtr(C);
        for (unsigned c = 0; c < C; ++c)
            inPtr[c] = input[c].data();
        std::vector<float> left(B), right(B);
        float* dst[2] = { left.data(), right.data() };
        for (unsigned g = 1; g <= 7; ++g)
            TASK_CHECK(conv2.QueueInputTime(
                static_cast<std::uint64_t>(2 * g * B), 0,
                stream.events[g - 1].bank));
        TASK_CHECK(!conv2.QueueInputTime(16ull * B, 0, rejected));
        // Process past the retirement point of the first generations.
        for (unsigned block = 0; block < 12; ++block)
            TASK_CHECK(conv2.Process(inPtr.data(), dst, B));
        // Slots of events at 2B..6B have retired: a new switch is accepted.
        TASK_CHECK(conv2.QueueInputTime(16ull * B, 4, rejected));
        return 0;
    }

    int timelineInvalidEvents()
    {
        Lcg rng;
        const unsigned C = 4, B = 64, K = 80;
        Stream stream = makeStream(C, 6 * B, K, rng);
        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(1, B, K, stream.initial));
        FilterBank good = makeBank(C, K, rng, 0.5f, false);

        std::vector<std::vector<float>> in(C, std::vector<float>(B));
        std::vector<const float*> inPtr(C);
        for (unsigned c = 0; c < C; ++c)
            inPtr[c] = in[c].data();
        std::vector<float> left(B), right(B);
        float* dst[2] = { left.data(), right.data() };

        TASK_CHECK(conv.QueueInputTime(2 * B, 0, good));
        TASK_CHECK(!conv.QueueInputTime(2 * B, 0, good));   // not strictly greater
        TASK_CHECK(!conv.QueueInputTime(4 * B - 1, 0, good)); // spacing < 2B
        TASK_CHECK(!conv.QueueInputTime(5 * B, B + 1, good)); // fade out of range
        FilterBank wrong(2 * C + 1);
        TASK_CHECK(!conv.QueueInputTime(5 * B, 0, wrong));  // bad dimensions
        FilterBank nanBank = copyBank(good);
        nanBank[0][0] = std::nanf("");
        TASK_CHECK(!conv.QueueInputTime(5 * B, 0, nanBank)); // non-finite
        FilterBank longBank = copyBank(good);
        longBank[1].resize(K + 1, 0.f);
        TASK_CHECK(!conv.QueueInputTime(5 * B, 0, longBank)); // too long
        // Commit one block: an event before the committed position is illegal.
        TASK_CHECK(conv.Process(inPtr.data(), dst, B));
        TASK_CHECK(!conv.QueueInputTime(B - 1, 0, good));

        // Only the valid event survives; audio matches the reference on a
        // freshly configured instance (the rejected calls changed nothing).
        Stream refStream = stream;
        refStream.events.push_back(RefEvent{ 2 * B, 0, copyBank(good) });
        InputTimeConvolver convRef;
        TASK_CHECK(convRef.ConfigureInputTime(1, B, K, stream.initial));
        auto got = runConvolver(convRef, refStream, { B }, B, { 100000 });
        auto want = expectedDelayed(refStream, B, K);
        TASK_CHECK(closeVectors(got[0], want[0]));
        return 0;
    }

    int timelineSpacingAfterPrune()
    {
        // The 2B spacing rule must still reject an event whose predecessor
        // has already been pruned out of the active event list.
        Lcg rng;
        const unsigned C = 4, B = 32, K = 20;
        FilterBank initial = makeBank(C, K, rng, 0.5f, false);
        FilterBank nextA = makeBank(C, K, rng, 0.5f, false);
        FilterBank nextB = makeBank(C, K, rng, 0.5f, false);
        InputTimeConvolver conv;
        TASK_CHECK(conv.ConfigureInputTime(1, B, K, initial));
        TASK_CHECK(conv.QueueInputTime(2 * B, 0, nextA));

        std::vector<std::vector<float>> in(C, std::vector<float>(B));
        std::vector<const float*> inPtr(C);
        for (unsigned c = 0; c < C; ++c)
            inPtr[c] = in[c].data();
        std::vector<float> left(B), right(B);
        float* dst[2] = { left.data(), right.data() };
        // Process two blocks: the F=0 event at 2B is then fully in the past
        // and pruned, while committed (2B) still leaves room to queue later.
        for (unsigned block = 0; block < 2; ++block)
            TASK_CHECK(conv.Process(inPtr.data(), dst, B));

        // A new event only one partition after the pruned one is illegal.
        TASK_CHECK(!conv.QueueInputTime(3 * B, 0, nextB));
        // Two partitions of separation is accepted.
        TASK_CHECK(conv.QueueInputTime(4 * B, 0, nextB));
        return 0;
    }

    // ---------------------------------------------------------------------
    // pipeline group: real AmbisonicBinauralizer, chunking, lifecycle
    // ---------------------------------------------------------------------

    // Global C++ heap counters: the real-time path must not allocate.
    unsigned g_newCalls = 0;
    unsigned g_deleteCalls = 0;

    std::vector<std::vector<float>> runBinauralizer(spaudio::AmbisonicBinauralizer& bin,
        const Stream& stream,
        const std::vector<unsigned>& chunks,
        unsigned blockSize,
        const std::vector<unsigned>& drainCaps,
        unsigned long long& newDuringRt,
        unsigned long long& deleteDuringRt,
        bool queueEvents = true)
    {
        const std::size_t frames = stream.input.empty() ? 0 : stream.input[0].size();
        spaudio::BFormat bf;
        BAIL(bf.Configure(stream.channels == 4 ? 1 :
            (stream.channels == 9 ? 2 : 3), true, blockSize));
        std::vector<std::vector<float>> out(2);
        std::size_t pos = 0;
        std::size_t nextEvent = 0;
        unsigned chunkIndex = 0;
        newDuringRt = 0;
        deleteDuringRt = 0;
        while (pos < frames)
        {
            unsigned n = chunks[chunkIndex % chunks.size()];
            if (n > blockSize)
                n = blockSize;
            if (static_cast<std::size_t>(n) > frames - pos)
                n = static_cast<unsigned>(frames - pos);
            if (queueEvents)
            {
                while (nextEvent < stream.events.size()
                    && stream.events[nextEvent].at < pos + n)
                {
                    const RefEvent& ev = stream.events[nextEvent];
                    BAIL(bin.QueueInputTime(ev.at, ev.fade, ev.bank));
                    ++nextEvent;
                }
            }
            bf.Reset();
            for (unsigned c = 0; c < stream.channels; ++c)
                std::memcpy(bf.GetChannelPointer(c),
                    stream.input[c].data() + pos, n * sizeof(float));
            std::vector<float> left(n), right(n);
            float* dst[2] = { left.data(), right.data() };
            const unsigned beforeNew = g_newCalls;
            const unsigned beforeDel = g_deleteCalls;
            bin.Process(&bf, dst, n);
            newDuringRt += g_newCalls - beforeNew;
            deleteDuringRt += g_deleteCalls - beforeDel;
            out[0].insert(out[0].end(), left.begin(), left.end());
            out[1].insert(out[1].end(), right.begin(), right.end());
            pos += n;
            ++chunkIndex;
        }
        std::size_t capIndex = 0;
        for (;;)
        {
            const std::size_t cap = drainCaps[capIndex % drainCaps.size()];
            ++capIndex;
            std::vector<float> left(cap), right(cap);
            float* dst[2] = { left.data(), right.data() };
            const unsigned beforeNew = g_newCalls;
            const unsigned beforeDel = g_deleteCalls;
            const std::size_t got = bin.DrainInputTime(dst, cap);
            newDuringRt += g_newCalls - beforeNew;
            deleteDuringRt += g_deleteCalls - beforeDel;
            if (got == 0)
                break;
            out[0].insert(out[0].end(), left.begin(), left.begin() + got);
            out[1].insert(out[1].end(), right.begin(), right.begin() + got);
        }
        return out;
    }

    int pipelineChunking()
    {
        Lcg rng;
        const unsigned C = 9, B = 64, K = 350, N = 11 * B + 23;
        Stream stream = makeStream(C, N, K, rng, 0.5f);
        stream.events.push_back(RefEvent{ 2 * B + 11, 0, makeBank(C, K, rng, 0.6f, false) });
        stream.events.push_back(RefEvent{ 4 * B + 11, B, makeBank(C, K, rng, 0.6f, false) });
        stream.events.push_back(RefEvent{ 6 * B + 11, 1, makeBank(C, K, rng, 0.6f, false) });

        const std::vector<unsigned> patterns[] = {
            { 1 }, { 3 }, { 17 }, { B }, { 1, 3, 17, B }, { 33, 7, B, 2 }
        };
        std::vector<float> refLeft;
        for (unsigned p = 0; p < sizeof(patterns) / sizeof(patterns[0]); ++p)
        {
            spaudio::AmbisonicBinauralizer bin;
            TASK_CHECK(bin.ConfigureInputTime(2, B, K, stream.initial));
            TASK_CHECK(bin.InputTimeLatency() == B);
            unsigned long long newRt, delRt;
            auto got = runBinauralizer(bin, stream, patterns[p], B,
                std::vector<unsigned>{ 1, 3, 17, 100000 }, newRt, delRt);
            TASK_CHECK(got[0].size() == N + B + K - 1);
            auto want = expectedDelayed(stream, B, K);
            TASK_CHECK(closeVectors(got[0], want[0]));
            TASK_CHECK(closeVectors(got[1], want[1]));
            TASK_CHECK(newRt == 0);
            TASK_CHECK(delRt == 0);
            if (p == 0)
                refLeft = got[0];
            else
                TASK_CHECK(closeVectors(got[0], refLeft));
        }
        return 0;
    }

    int pipelineShortAndZero()
    {
        Lcg rng;
        const unsigned C = 4, B = 128, K = 200;

        // Material shorter than B with a non-block-aligned ending.
        Stream shortStream = makeStream(C, 37, K, rng);
        spaudio::AmbisonicBinauralizer bin;
        TASK_CHECK(bin.ConfigureInputTime(1, B, K, shortStream.initial));
        unsigned long long newRt, delRt;
        auto got = runBinauralizer(bin, shortStream, { 17, 20 }, B,
            std::vector<unsigned>{ 5, 100000 }, newRt, delRt);
        auto want = expectedDelayed(shortStream, B, K);
        TASK_CHECK(got[0].size() == 37 + B + K - 1);
        TASK_CHECK(closeVectors(got[0], want[0]));
        TASK_CHECK(closeVectors(got[1], want[1]));

        // N = 0: nothing is delivered, and zero-capacity drains do not end.
        spaudio::AmbisonicBinauralizer bin2;
        TASK_CHECK(bin2.ConfigureInputTime(1, B, K, shortStream.initial));
        float* nullDst[2] = { nullptr, nullptr };
        TASK_CHECK(bin2.DrainInputTime(nullDst, 0) == 0);
        TASK_CHECK(bin2.DrainInputTime(nullDst, 0) == 0);
        // Processing is still allowed after the capacity-0 probes.
        spaudio::BFormat bf;
        TASK_CHECK(bf.Configure(1, true, B));
        bf.Reset();
        bf.GetChannelPointer(0)[0] = 0.5f;
        float l[1], r[1];
        float* dst[2] = { l, r };
        bin2.Process(nullptr, dst, 0); // n=0, null input allowed, no advance
        bin2.Process(&bf, dst, 1);     // one real frame
        // Now really end it: Process and Drain together deliver exactly
        // N + B + K - 1 frames (the single Process call already handed one).
        std::vector<float> lo(1000), ro(1000);
        float* big[2] = { lo.data(), ro.data() };
        std::size_t total = 1; // frame already delivered by Process(&bf, 1)
        for (;;)
        {
            const std::size_t d = bin2.DrainInputTime(big, 1000);
            if (d == 0)
                break;
            total += d;
        }
        TASK_CHECK(total == 1 + B + K - 1);
        TASK_CHECK(!bin2.QueueInputTime(0, 0, shortStream.initial)); // ended

        // Pure N = 0: configure, never process, drain repeatedly -> nothing.
        spaudio::AmbisonicBinauralizer bin3;
        TASK_CHECK(bin3.ConfigureInputTime(1, B, K, shortStream.initial));
        std::vector<float> zl(100), zr(100);
        float* zdst[2] = { zl.data(), zr.data() };
        TASK_CHECK(bin3.DrainInputTime(zdst, 100) == 0);
        TASK_CHECK(bin3.DrainInputTime(zdst, 100) == 0);
        TASK_CHECK(bin3.DrainInputTime(zdst, 100) == 0);
        return 0;
    }

    int pipelineReset()
    {
        Lcg rng;
        const unsigned C = 4, B = 64, K = 120, N = 5 * B;
        Stream stream = makeStream(C, N, K, rng);
        stream.events.push_back(RefEvent{ 2 * B, 3, makeBank(C, K, rng, 0.5f, false) });

        spaudio::AmbisonicBinauralizer bin;
        TASK_CHECK(bin.ConfigureInputTime(1, B, K, stream.initial));
        unsigned long long newRt, delRt;
        auto first = runBinauralizer(bin, stream, { 17 }, B,
            std::vector<unsigned>{ 100000 }, newRt, delRt);

        // Reset restores the initial bank, input index 0 and the B delay.
        bin.Reset();
        auto second = runBinauralizer(bin, stream, { 17 }, B,
            std::vector<unsigned>{ 100000 }, newRt, delRt);
        TASK_CHECK(closeVectors(first[0], second[0]));
        TASK_CHECK(closeVectors(first[1], second[1]));

        // After reset the old queued event is gone and the timeline restarts.
        spaudio::AmbisonicBinauralizer bin2;
        TASK_CHECK(bin2.ConfigureInputTime(1, B, K, stream.initial));
        TASK_CHECK(bin2.QueueInputTime(B, 0, stream.events[0].bank));
        bin2.Reset();
        Stream noEvents = stream;
        noEvents.events.clear();
        auto plain = runBinauralizer(bin2, noEvents, { B }, B,
            std::vector<unsigned>{ 100000 }, newRt, delRt);
        auto want = expectedDelayed(noEvents, B, K);
        TASK_CHECK(closeVectors(plain[0], want[0]));
        return 0;
    }

    int pipelineFailureThenContinue()
    {
        Lcg rng;
        const unsigned C = 4, B = 64, K = 100, N = 4 * B;
        Stream stream = makeStream(C, N, K, rng);
        spaudio::AmbisonicBinauralizer bin;
        TASK_CHECK(bin.ConfigureInputTime(1, B, K, stream.initial));
        FilterBank bad(2 * C + 1);
        TASK_CHECK(!bin.QueueInputTime(B, 0, bad));
        FilterBank good = makeBank(C, K, rng, 0.5f, false);
        TASK_CHECK(bin.QueueInputTime(2 * B, 5, good));
        stream.events.push_back(RefEvent{ 2 * B, 5, copyBank(good) });
        unsigned long long newRt, delRt;
        auto got = runBinauralizer(bin, stream, { 1, 3, 17 }, B,
            std::vector<unsigned>{ 7, 100000 }, newRt, delRt,
            false); // event was queued manually above
        auto want = expectedDelayed(stream, B, K);
        TASK_CHECK(closeVectors(got[0], want[0]));
        TASK_CHECK(closeVectors(got[1], want[1]));

        // Reconfiguration can move between orders and partition sizes.
        TASK_CHECK(bin.ConfigureInputTime(3, 128, 257,
            makeBank(16, 257, rng, 0.4f, false)));
        TASK_CHECK(bin.InputTimeLatency() == 128);
        return 0;
    }

    int pipelineFrameCounts()
    {
        Lcg rng;
        struct Shape { unsigned C; unsigned B; unsigned K; unsigned N; };
        const Shape shapes[] = {
            { 4, 32, 1, 1 },
            { 4, 32, 31, 33 },
            { 9, 64, 200, 201 },
            { 16, 128, 8192, 300 },
            { 4, 512, 513, 777 }
        };
        for (const Shape& s : shapes)
        {
            const unsigned order = s.C == 4 ? 1 : (s.C == 9 ? 2 : 3);
            Stream stream = makeStream(s.C, s.N, s.K, rng, 0.3f);
            spaudio::AmbisonicBinauralizer bin;
            TASK_CHECK(bin.ConfigureInputTime(order, s.B, s.K, stream.initial));
            unsigned long long newRt, delRt;
            auto got = runBinauralizer(bin, stream, { 1, 3, 17, s.B }, s.B,
                std::vector<unsigned>{ 1, 2, 100000 }, newRt, delRt);
            TASK_CHECK(got[0].size() == s.N + s.B + s.K - 1);
            TASK_CHECK(got[1].size() == s.N + s.B + s.K - 1);
            auto want = expectedDelayed(stream, s.B, s.K);
            TASK_CHECK(closeVectors(got[0], want[0]));
            TASK_CHECK(closeVectors(got[1], want[1]));
            // Repeated draining after exhaustion keeps returning zero.
            std::vector<float> l(16), r(16);
            float* dst[2] = { l.data(), r.data() };
            TASK_CHECK(bin.DrainInputTime(dst, 16) == 0);
            TASK_CHECK(bin.DrainInputTime(dst, 16) == 0);
        }
        return 0;
    }

    int pipelineLegacyUntouched()
    {
        // The fixed-HRTF production path must keep behaving as before.
        spaudio::AmbisonicBinauralizer bin;
        unsigned taps = 0;
        TASK_CHECK(bin.Configure(1, true, 48000, 64, taps, "", false));
        TASK_CHECK(taps > 1 && taps < 4096);
        TASK_CHECK(bin.InputTimeLatency() == 0);
        spaudio::BFormat in;
        TASK_CHECK(in.Configure(1, true, 64));
        float l[64], r[64];
        float* out[2] = { l, r };
        in.Reset();
        in.GetChannelPointer(0)[0] = 0.25f;
        bin.Process(&in, out, 64);
        double energy = 0.0;
        for (unsigned i = 0; i < 64; ++i)
        {
            TASK_CHECK(std::isfinite(l[i]) && std::isfinite(r[i]));
            energy += static_cast<double>(l[i]) * l[i]
                + static_cast<double>(r[i]) * r[i];
        }
        TASK_CHECK(energy > 1e-9 && energy < 100.0);
        return 0;
    }

} // namespace

// ---------------------------------------------------------------------
// Global allocation counters. Only Configure/Queue may allocate; the
// Process/Drain real-time path must show zero C++ heap operations.
// ---------------------------------------------------------------------

void* operator new(std::size_t size)
{
    ++g_newCalls;
    void* p = std::malloc(size);
    if (p == nullptr)
        throw std::bad_alloc();
    return p;
}

void* operator new[](std::size_t size)
{
    ++g_newCalls;
    void* p = std::malloc(size);
    if (p == nullptr)
        throw std::bad_alloc();
    return p;
}

void operator delete(void* p) noexcept
{
    ++g_deleteCalls;
    std::free(p);
}

void operator delete[](void* p) noexcept
{
    ++g_deleteCalls;
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept
{
    ++g_deleteCalls;
    std::free(p);
}

void operator delete[](void* p, std::size_t) noexcept
{
    ++g_deleteCalls;
    std::free(p);
}

const struct task_case task_cases[] = {
    { "kernels", "asymmetric_binaural", kernelsAsymmetric },
    { "kernels", "long_sparse_partitions", kernelsLongSparse },
    { "kernels", "long_dense_partitions", kernelsLongDense },
    { "kernels", "silent_and_partial_banks", kernelsSilent },
    { "kernels", "single_tap_max_partition", kernelsSingleTapAndMaxPartition },
    { "kernels", "configuration_validation", kernelsValidation },
    { "timeline", "pulse_keeps_old_tail", timelinePulseCounterexample },
    { "timeline", "fade_zero_one_and_block", timelineFades },
    { "timeline", "four_overlapping_generations", timelineFourGenerations },
    { "timeline", "slot_full_reject_and_reuse", timelineSlotPool },
    { "timeline", "invalid_events_rejected", timelineInvalidEvents },
    { "timeline", "spacing_enforced_after_prune", timelineSpacingAfterPrune },
    { "pipeline", "chunking_equivalence", pipelineChunking },
    { "pipeline", "short_material_and_zero_input", pipelineShortAndZero },
    { "pipeline", "reset_restores_initial", pipelineReset },
    { "pipeline", "failure_then_continue", pipelineFailureThenContinue },
    { "pipeline", "delivery_frame_counts", pipelineFrameCounts },
    { "pipeline", "legacy_fixed_hrtf_path", pipelineLegacyUntouched },
};

const std::size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
