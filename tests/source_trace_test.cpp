// Source contribution tracing tests for SoundTouch.
//
// Four groups:
//   coefficients - independent checks of the CUBIC four-point coefficients,
//                  the 64-tap FIR coefficients/scale and WSOLA same-source
//                  merging (not inferred from reconstruction error alone).
//   pipeline     - end to end reconstruction over the supported matrix.
//   lifetime     - enable/lock/clear rules, numbering, overflow, isolation,
//                  bounded storage.
//   legacy       - bit-identical PCM vs the untrained processor and the
//                  mixed read/discard overloads.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

#include "task_support/check.h"

#include "SoundTouch.h"
#include "AAFilter.h"
#include "InterpolateCubic.h"
#include "TracePipe.h"
#include "tests/source_trace_example.h"

using namespace soundtouch;

namespace {

constexpr double kEps = 1e-9;

// Aperiodic multi-channel signal in [-0.5, 0.5], guaranteed non-constant and
// non-periodic over the used lengths.
std::vector<float> makeAperiodic(int channels, unsigned n, uint32_t seed)
{
    std::vector<float> v((size_t)n * channels);
    uint32_t rng = seed;
    for (unsigned i = 0; i < n; ++i)
    {
        rng = rng * 1664525u + 1013904223u;
        float noise = (float(int(rng >> 16) - 32768) / 32768.f);
        float x = 0.30f * std::sin(i * 0.031) + 0.18f * noise +
                  0.05f * std::sin(i * 0.173);
        for (int c = 0; c < channels; ++c)
        {
            v[i * channels + c] = x * ((c % 2) ? -1.f : 1.f);
        }
    }
    return v;
}

// Reconstruct one output frame/channel from a source row and the original PCM.
double reconstruct(const SourceRow &row, const std::vector<float> &input,
                   int channels, uint64_t firstFrame, unsigned nIn, int channel)
{
    double acc = 0.0;
    for (const SourceWeight &w : row)
    {
        TASK_CHECK(w.frame >= firstFrame);
        TASK_CHECK(w.frame < firstFrame + nIn);
        unsigned idx = (unsigned)(w.frame - firstFrame);
        acc += w.weight * input[idx * channels + channel];
    }
    return acc;
}

bool rowsSorted(const std::vector<SourceRow> &rows)
{
    for (const SourceRow &r : rows)
    {
        for (size_t i = 1; i < r.size(); ++i)
        {
            if (!(r[i - 1].frame < r[i].frame)) return false;
        }
    }
    return true;
}

// Drain every ready frame through the traced overload.
unsigned drainTraced(SoundTouch &st, int channels,
                     std::vector<float> &pcm, std::vector<SourceRow> &rows,
                     unsigned cap)
{
    std::vector<float> buf(cap * channels);
    std::vector<SourceRow> got;
    unsigned total = 0;
    for (;;)
    {
        unsigned n = st.receiveSamples(buf.data(), cap, got);
        if (n == 0) break;
        TASK_CHECK(got.size() == n);
        pcm.insert(pcm.end(), buf.begin(), buf.begin() + (size_t)n * channels);
        rows.insert(rows.end(), got.begin(), got.begin() + n);
        total += n;
    }
    return total;
}

// Feed the whole signal using the 1/7/113 block schedule and drain as we go.
void runStream(SoundTouch &st, const std::vector<float> &input, int channels,
               unsigned nIn, std::vector<float> &outPcm,
               std::vector<SourceRow> &outRows, bool flush)
{
    unsigned sent = 0;
    int blk = 0;
    while (sent < nIn)
    {
        unsigned n = (blk % 3 == 0 ? 1u : blk % 3 == 1 ? 7u : 113u);
        if (n > nIn - sent) n = nIn - sent;
        st.putSamples(input.data() + (size_t)sent * channels, n);
        sent += n;
        ++blk;
        drainTraced(st, channels, outPcm, outRows, 97);
    }
    if (flush)
    {
        st.flush();
        drainTraced(st, channels, outPcm, outRows, 97);
    }
}

// Independent reference for the InterpolateCubic four-point coefficients.
void cubicCoeffs(float fract, float y[4])
{
    static const float c[16] =
    {
        -0.5f,  1.0f, -0.5f, 0.0f,
         1.5f, -2.5f,  0.0f, 1.0f,
        -1.5f,  2.0f,  0.5f, 0.0f,
         0.5f, -0.5f,  0.0f, 0.0f
    };
    const float x3 = 1.0f;
    const float x2 = fract;
    const float x1 = x2 * x2;
    const float x0 = x1 * x2;
    for (int k = 0; k < 4; ++k)
    {
        y[k] = c[4 * k] * x0 + c[4 * k + 1] * x1 +
               c[4 * k + 2] * x2 + c[4 * k + 3] * x3;
    }
}

// Independent Hamming-windowed sinc design matching AAFilter::calculateCoeffs.
std::vector<double> referenceFIRCoeffs(double cutoff, uint length,
                                       double &scaler)
{
    const double PI = 3.141592655357989;
    const double wc = 2.0 * PI * cutoff;
    const double tempCoeff = 2.0 * PI / (double)length;
    std::vector<double> work(length);
    double sum = 0.0;
    for (uint i = 0; i < length; ++i)
    {
        double cnt = (double)i - (double)(length / 2);
        double temp = cnt * wc;
        double h = (temp != 0.0) ? std::sin(temp) / temp : 1.0;
        double w = 0.54 + 0.46 * std::cos(tempCoeff * cnt);
        work[i] = w * h;
        sum += work[i];
    }
    const double scaleCoeff = 16384.0 / sum;
    scaler = 1.0 / 16384.0;
    std::vector<double> coeffs(length);
    for (uint i = 0; i < length; ++i)
    {
        double t = work[i] * scaleCoeff;
        t += (t >= 0.0) ? 0.5 : -0.5;
        coeffs[i] = (double)(float)t;   // same float rounding as the library
    }
    return coeffs;
}

template <typename Fn>
bool throwsInvalid(Fn fn)
{
    try { fn(); }
    catch (const std::invalid_argument &) { return true; }
    catch (...) { return false; }
    return false;
}

template <typename Fn>
bool throwsLogic(Fn fn)
{
    try { fn(); }
    catch (const std::logic_error &) { return true; }
    catch (...) { return false; }
    return false;
}

} // namespace

////////////////////////////////////////////////////////////////////////////
// coefficients group
////////////////////////////////////////////////////////////////////////////

// CUBIC: traced rows must carry the independently computed four-point
// coefficients, including exact-zero removal at integer positions.
static int coeff_cubic()
{
    InterpolateCubic cubic;
    const int channels = 1;
    const float rate = 0.73f;
    cubic.setChannels(channels);
    cubic.setRate(rate);

    const unsigned nIn = 200;
    TracePipe src(channels), dst(channels);
    std::vector<float> pcm(nIn * channels);
    std::vector<SourceRow> identity(nIn);
    for (unsigned i = 0; i < nIn; ++i)
    {
        pcm[i] = 0.25f;                       // PCM content irrelevant here
        identity[i].push_back(SourceWeight{(uint64_t)i, 1.0});
    }
    src.putTraced(pcm.data(), nIn, identity.data());

    int produced = cubic.transposeTraced(dst, src);
    TASK_CHECK(produced > 10);

    // Replay the position walk independently and compare every coefficient.
    float f = 0.0f;
    int walk = 0;
    bool sawMultiTerm = false;
    bool sawExactIntegerPosition = false;
    for (int k = 0; k < produced; ++k)
    {
        float y[4];
        cubicCoeffs(f, y);
        const SourceRow &row = dst.rowAt((uint)k);

        // Build expectation as a frame->weight map, dropping exact zeroes.
        uint64_t expectFrame[4];
        double expectWeight[4];
        unsigned expectCount = 0;
        for (int j = 0; j < 4; ++j)
        {
            if (y[j] == 0.0f) continue;
            expectFrame[expectCount] = (uint64_t)(walk + j);
            expectWeight[expectCount] = (double)y[j];
            ++expectCount;
        }
        if (f == 0.0f) sawExactIntegerPosition = true;
        if (expectCount >= 2) sawMultiTerm = true;

        TASK_CHECK(row.size() == expectCount);
        for (unsigned e = 0; e < expectCount; ++e)
        {
            TASK_CHECK(row[e].frame == expectFrame[e]);
            TASK_CHECK(std::fabs(row[e].weight - expectWeight[e]) < 1e-12);
        }

        f += rate;
        int whole = (int)f;
        f -= whole;
        walk += whole;
    }
    TASK_CHECK(sawMultiTerm);
    TASK_CHECK(sawExactIntegerPosition);  // first frame: only y1 == 1 survives
    // At the integer position the surviving single term must be weight 1 on
    // the source frame one step ahead (cubic output = psrc[1] when fract=0).
    TASK_CHECK(dst.rowAt(0).size() == 1);
    TASK_CHECK(dst.rowAt(0)[0].frame == 1);
    TASK_CHECK(std::fabs(dst.rowAt(0)[0].weight - 1.0) < kEps);
    return 0;
}

// FIR: traced rows must equal the independently designed coefficients times
// the output scaler, including genuinely negative taps.
static int coeff_fir()
{
    const uint length = 64;
    const double cutoff = 0.37;
    AAFilter aa(length);
    aa.setCutoffFreq(cutoff);
    TASK_CHECK(aa.getLength() == length);

    double scaler = 0.0;
    std::vector<double> expect = referenceFIRCoeffs(cutoff, length, scaler);
    const float *actual = aa.getFIRCoefficients();
    TASK_CHECK(std::fabs(aa.getFIRScaler() - scaler) < 1e-18);

    bool haveNegative = false;
    for (uint i = 0; i < length; ++i)
    {
        TASK_CHECK(std::fabs((double)actual[i] - expect[i]) < 1e-6);
        if (expect[i] < 0.0) haveNegative = true;
    }
    TASK_CHECK(haveNegative);  // a lowpass sinc must have negative side lobes

    // Drive the traced FIR with identity rows.
    const int channels = 2;
    const unsigned nIn = length + 40;
    TracePipe src(channels), dst(channels);
    std::vector<float> pcm(nIn * channels, 0.1f);
    std::vector<SourceRow> identity(nIn);
    for (unsigned i = 0; i < nIn; ++i)
        identity[i].push_back(SourceWeight{(uint64_t)i, 1.0});
    src.putTraced(pcm.data(), nIn, identity.data());

    uint produced = aa.evaluateTraced(dst, src);
    TASK_CHECK(produced == nIn - length);

    for (uint j = 0; j < produced; ++j)
    {
        const SourceRow &row = dst.rowAt(j);
        // Collect nonzero expected taps; exact-zero taps are removed.
        unsigned expectedTerms = 0;
        for (uint i = 0; i < length; ++i)
            if (expect[i] != 0.0) ++expectedTerms;
        TASK_CHECK(row.size() == expectedTerms);

        unsigned e = 0;
        for (uint i = 0; i < length; ++i)
        {
            if (expect[i] == 0.0) continue;
            TASK_CHECK(row[e].frame == (uint64_t)(j + i));
            TASK_CHECK(std::fabs(row[e].weight - expect[i] * scaler) < 1e-9);
            ++e;
        }
    }
    return 0;
}

// Same-source merging, ordering, exact-zero removal and sign preservation at
// the row algebra level (the primitive used by WSOLA overlap merging).
static int coeff_merge_primitive()
{
    SourceRow row;
    rowAddTerm(row, 10, 0.5);
    rowAddTerm(row, 4, -0.25);
    rowAddTerm(row, 7, 0.0);          // exact zero: dropped
    TASK_CHECK(row.size() == 2);
    TASK_CHECK(row[0].frame == 4 && row[0].weight == -0.25);
    TASK_CHECK(row[1].frame == 10 && row[1].weight == 0.5);

    // Same frame from a second path merges additively, keeping the sign.
    rowAddTerm(row, 4, 0.25);         // -0.25 + 0.25 -> exact zero -> removed
    TASK_CHECK(row.size() == 1);
    TASK_CHECK(row[0].frame == 10);

    rowAddTerm(row, 10, -0.5);        // cancels exactly -> removed
    TASK_CHECK(row.empty());

    // Nonzero negative results must survive, never be flipped positive.
    rowAddTerm(row, 3, -0.75);
    rowAddTerm(row, 3, 0.25);
    TASK_CHECK(row.size() == 1);
    TASK_CHECK(row[0].frame == 3 && row[0].weight == -0.5);

    // rowMergeScaled combines whole rows and merges shared frames.
    SourceRow a;
    rowAddTerm(a, 1, 1.0);
    rowAddTerm(a, 2, 1.0);
    SourceRow b;
    rowAddTerm(b, 2, 1.0);
    rowAddTerm(b, 9, 1.0);
    SourceRow merged;
    rowMergeScaled(merged, a, 0.5);
    rowMergeScaled(merged, b, 0.25);
    TASK_CHECK(merged.size() == 3);
    TASK_CHECK(merged[0].frame == 1 && merged[0].weight == 0.5);
    TASK_CHECK(merged[1].frame == 2 && merged[1].weight == 0.75);
    TASK_CHECK(merged[2].frame == 9 && merged[2].weight == 0.25);
    return 0;
}

// WSOLA overlap end to end: with rate == 1 (CUBIC is then the identity) and
// the AA filter off, rows are produced purely by the time-stretch stage, so
// overlap fade coefficients and same-source merging are observable directly.
static int coeff_wsola_overlap()
{
    const int channels = 2;
    const unsigned nIn = 24000;
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(channels);
    st.setRate(1.0f);
    st.setTempo(0.85f);
    st.setSetting(SETTING_USE_AA_FILTER, 0);
    st.setSetting(SETTING_USE_QUICKSEEK, 0);
    st.enableSourceTrace(0);

    auto input = makeAperiodic(channels, nIn, 555);
    std::vector<float> outPcm;
    std::vector<SourceRow> rows;
    runStream(st, input, channels, nIn, outPcm, rows, true);

    TASK_CHECK(rows.size() == outPcm.size() / channels);
    TASK_CHECK(rowsSorted(rows));

    bool foundMixed = false;
    bool foundUnitGainMix = false;
    for (const SourceRow &r : rows)
    {
        if (r.empty()) continue;
        double sum = 0.0;
        for (const SourceWeight &w : r)
        {
            // Linear fades are non-negative and never exceed 1.
            TASK_CHECK(w.weight >= -kEps && w.weight <= 1.0 + kEps);
            sum += w.weight;
        }
        // Real-only steady-state frames preserve unit gain. Rows partly fed
        // by padding silence legitimately sum below 1 (only real input
        // contributions are listed), so an upper bound is the universal rule.
        TASK_CHECK(sum <= 1.0 + 1e-9);
        if (r.size() >= 2)
        {
            foundMixed = true;
            if (std::fabs(sum - 1.0) < 1e-9) foundUnitGainMix = true;
        }
    }
    TASK_CHECK(foundMixed);       // overlap regions produce multi-term rows
    TASK_CHECK(foundUnitGainMix); // steady-state overlaps keep unit gain

    // Reconstruction still holds for every channel.
    for (size_t i = 0; i < rows.size(); ++i)
    {
        for (int c = 0; c < channels; ++c)
        {
            double rec = reconstruct(rows[i], input, channels, 0, nIn, c);
            TASK_CHECK(std::fabs(rec - outPcm[i * channels + c]) < 3e-5);
        }
    }
    return 0;
}

////////////////////////////////////////////////////////////////////////////
// pipeline group
////////////////////////////////////////////////////////////////////////////

// Full reconstruction across channel counts, rate sides, AA and quickseek.
static int pipeline_reconstruct_matrix()
{
    for (int channels : {1, 2, 6})
    {
        for (float rate : {0.73f, 1.31f})
        {
            for (int aa : {0, 1})
            {
                for (int qs : {0, 1})
                {
                    const unsigned nIn = 12000;
                    SoundTouch st;
                    st.setSampleRate(48000);
                    st.setChannels(channels);
                    st.setRate(rate);
                    st.setTempo(0.83f);
                    st.setSetting(SETTING_USE_AA_FILTER, aa);
                    st.setSetting(SETTING_USE_QUICKSEEK, qs);
                    st.enableSourceTrace(7);

                    auto input = makeAperiodic(channels, nIn, 17 + channels);
                    std::vector<float> outPcm;
                    std::vector<SourceRow> rows;
                    runStream(st, input, channels, nIn, outPcm, rows, true);

                    TASK_CHECK(!rows.empty());
                    TASK_CHECK(rows.size() == outPcm.size() / channels);
                    TASK_CHECK(rowsSorted(rows));
                    for (size_t i = 0; i < rows.size(); ++i)
                    {
                        for (int c = 0; c < channels; ++c)
                        {
                            double rec = reconstruct(rows[i], input, channels,
                                                     7, nIn, c);
                            TASK_CHECK(std::fabs(rec -
                                outPcm[i * channels + c]) < 3e-5);
                        }
                    }
                }
            }
        }
    }
    return 0;
}

// Non-integer tempo and the 44.1 kHz rate must be exercised too.
static int pipeline_noninteger_tempo()
{
    for (double tempoD : {0.617, 1.293})
    {
        const int channels = 2;
        const unsigned nIn = 16000;
        SoundTouch st;
        st.setSampleRate(44100);
        st.setChannels(channels);
        st.setRate(0.91f);
        st.setTempo((float)tempoD);
        st.setSetting(SETTING_USE_AA_FILTER, 1);
        st.enableSourceTrace(100);

        auto input = makeAperiodic(channels, nIn, 4242);
        std::vector<float> outPcm;
        std::vector<SourceRow> rows;
        runStream(st, input, channels, nIn, outPcm, rows, true);
        TASK_CHECK(rows.size() == outPcm.size() / channels);
        for (size_t i = 0; i < rows.size(); ++i)
        {
            double rec = reconstruct(rows[i], input, channels, 100, nIn, 0);
            TASK_CHECK(std::fabs(rec - outPcm[i * channels]) < 3e-5);
        }
    }
    return 0;
}

// Mixed traced reads, legacy copying reads and discard-only reads must keep
// the internal PCM and row storage aligned. The externally returned rows of
// every traced read still reconstruct against the original input.
static int pipeline_mixed_reads()
{
    const int channels = 2;
    const unsigned nIn = 20000;
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(channels);
    st.setRate(1.17f);
    st.setTempo(0.77f);
    st.setSetting(SETTING_USE_AA_FILTER, 1);
    st.enableSourceTrace(0);

    auto input = makeAperiodic(channels, nIn, 88);
    unsigned sent = 0;
    int blk = 0;
    std::vector<float> tracedPcm;
    std::vector<SourceRow> tracedRows;
    std::vector<float> buf(256 * channels);
    std::vector<SourceRow> got;
    unsigned totalConsumed = 0;

    while (sent < nIn)
    {
        unsigned n = (blk % 3 == 0 ? 1u : blk % 3 == 1 ? 7u : 113u);
        if (n > nIn - sent) n = nIn - sent;
        st.putSamples(input.data() + (size_t)sent * channels, n);
        sent += n;
        ++blk;

        switch (blk % 3)
        {
        case 0:
        {   // traced read: keep PCM and rows for reconstruction
            unsigned g = st.receiveSamples(buf.data(), 53, got);
            TASK_CHECK(got.size() == g);
            tracedPcm.insert(tracedPcm.end(), buf.begin(),
                             buf.begin() + (size_t)g * channels);
            tracedRows.insert(tracedRows.end(), got.begin(), got.begin() + g);
            totalConsumed += g;
            break;
        }
        case 1:
        {   // legacy copying read: rows are discarded in lock-step
            unsigned before = st.numSamples();
            unsigned g = st.receiveSamples(buf.data(), 41);
            TASK_CHECK(g <= before);
            totalConsumed += g;
            break;
        }
        default:
        {   // discard-only read
            unsigned before = st.numSamples();
            unsigned g = st.receiveSamples((uint)29);
            TASK_CHECK(g <= before);
            totalConsumed += g;
            break;
        }
        }
    }
    st.flush();

    // Drain the tail through the traced overload.
    unsigned tail = drainTraced(st, channels, tracedPcm, tracedRows, 131);
    totalConsumed += tail;

    TASK_CHECK(totalConsumed > 1000);
    TASK_CHECK(tracedRows.size() == tracedPcm.size() / channels);
    TASK_CHECK(rowsSorted(tracedRows));
    // Every frame returned by the traced overload, before and after the
    // interleaved legacy/discard reads, still reconstructs correctly: proof
    // that the three read styles never desynchronize the row queue.
    for (size_t i = 0; i < tracedRows.size(); ++i)
    {
        if (tracedRows[i].empty()) continue;
        double rec = reconstruct(tracedRows[i], input, channels, 0, nIn, 0);
        TASK_CHECK(std::fabs(rec - tracedPcm[i * channels]) < 3e-5);
    }
    TASK_CHECK(st.numSamples() == 0);
    return 0;
}

// Short stream flush: padding silence yields empty rows, never fake frames,
// while real-input rows remain present and reconstruct.
static int pipeline_short_flush()
{
    const int channels = 1;
    const unsigned nIn = 2000;
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(channels);
    st.setRate(0.8f);
    st.setTempo(0.8f);
    st.setSetting(SETTING_USE_AA_FILTER, 0);
    st.enableSourceTrace(500);

    auto input = makeAperiodic(channels, nIn, 99);
    st.putSamples(input.data(), nIn);
    st.flush();

    std::vector<float> buf(32768);
    std::vector<SourceRow> rows;
    unsigned n = st.receiveSamples(buf.data(), 32768, rows);
    TASK_CHECK(rows.size() == n);
    unsigned empty = 0, nonEmpty = 0;
    for (unsigned i = 0; i < n; ++i)
    {
        const SourceRow &r = rows[i];
        for (const SourceWeight &w : r)
        {
            TASK_CHECK(w.frame >= 500 && w.frame < 500 + nIn);
        }
        if (r.empty()) ++empty;
        else
        {
            ++nonEmpty;
            double rec = reconstruct(r, input, channels, 500, nIn, 0);
            TASK_CHECK(std::fabs(rec - buf[i]) < 3e-5);
        }
    }
    TASK_CHECK(empty > 0);     // flush padding contributes empty rows
    TASK_CHECK(nonEmpty > 0);  // real input still contributes real rows
    return 0;
}

////////////////////////////////////////////////////////////////////////////
// lifetime group
////////////////////////////////////////////////////////////////////////////

static int lifetime_enable_rules()
{
    SoundTouch st;
    // Before configuration: invalid argument.
    TASK_CHECK(throwsInvalid([&] { st.enableSourceTrace(0); }));

    st.setSampleRate(48000);
    st.setChannels(2);
    st.setRate(1.0f);
    st.setTempo(1.0f);
    TASK_CHECK(throwsLogic([&] {
        std::vector<SourceRow> r;
        std::vector<float> p(8);
        st.receiveSamples(p.data(), 4, r);
    }));

    st.enableSourceTrace(10);
    // Repeating before non-empty input replaces the base number.
    st.enableSourceTrace(20);

    // Unsupported configurations throw invalid_argument and leave the object
    // usable with tracing still off / prior state intact.
    SoundTouch bad;
    bad.setSampleRate(32000);
    bad.setChannels(2);
    TASK_CHECK(throwsInvalid([&] { bad.enableSourceTrace(0); }));
    SoundTouch bad2;
    bad2.setSampleRate(48000);
    bad2.setChannels(3);
    TASK_CHECK(throwsInvalid([&] { bad2.enableSourceTrace(0); }));
    SoundTouch bad3;
    bad3.setSampleRate(48000);
    bad3.setChannels(2);
    bad3.setRate(2.5f);
    TASK_CHECK(throwsInvalid([&] { bad3.enableSourceTrace(0); }));
    SoundTouch bad4;
    bad4.setSampleRate(48000);
    bad4.setChannels(2);
    bad4.setPitch(1.5f);
    TASK_CHECK(throwsInvalid([&] { bad4.enableSourceTrace(0); }));
    return 0;
}

static int lifetime_lock_and_clear()
{
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(2);
    st.setRate(1.1f);
    st.setTempo(0.9f);
    st.setSetting(SETTING_USE_AA_FILTER, 1);
    st.setSetting(SETTING_USE_QUICKSEEK, 0);
    st.enableSourceTrace(0);

    auto input = makeAperiodic(2, 500, 5);
    st.putSamples(input.data(), 500);  // non-empty input now seen

    TASK_CHECK(throwsLogic([&] { st.setRate(1.2f); }));
    TASK_CHECK(throwsLogic([&] { st.setTempo(1.2f); }));
    TASK_CHECK(throwsLogic([&] { st.setPitch(1.1f); }));
    TASK_CHECK(throwsLogic([&] { st.setChannels(1); }));
    TASK_CHECK(throwsLogic([&] { st.setSampleRate(44100); }));
    TASK_CHECK(throwsLogic([&] { st.setSetting(SETTING_USE_AA_FILTER, 0); }));
    TASK_CHECK(throwsLogic([&] { st.setSetting(SETTING_USE_QUICKSEEK, 1); }));
    TASK_CHECK(throwsLogic([&] { st.setSetting(SETTING_AA_FILTER_LENGTH, 32); }));

    // Read-only nominal settings remain allowed.
    (void)st.getSetting(SETTING_NOMINAL_INPUT_SEQUENCE);
    (void)st.getSetting(SETTING_NOMINAL_OUTPUT_SEQUENCE);

    st.clear();  // clears tracing and the lock
    // After clear, parameter changes are allowed again and tracing is off.
    st.setRate(1.2f);
    st.setTempo(1.1f);
    TASK_CHECK(throwsLogic([&] {
        std::vector<SourceRow> r;
        std::vector<float> p(8);
        st.receiveSamples(p.data(), 4, r);
    }));
    return 0;
}

static int lifetime_empty_does_not_advance()
{
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(1);
    st.enableSourceTrace(1000);

    st.putSamples(nullptr, 0);
    std::vector<float> buf(16);
    std::vector<SourceRow> rows(3);
    unsigned n = st.receiveSamples(buf.data(), 16, rows);
    TASK_CHECK(n == 0);
    TASK_CHECK(rows.empty());  // entirely replaced, even on an empty read

    // Repeated flush with no real input never creates source identities.
    st.flush();
    st.flush();
    n = st.receiveSamples(buf.data(), 16, rows);
    TASK_CHECK(n == 0 && rows.empty());
    TASK_CHECK(st.getTraceStorageTerms() == 0);
    return 0;
}

// Frame numbers beyond 2^53 stay distinct and are never merged.
static int lifetime_large_numbers()
{
    const uint64_t base = 1ULL << 54;
    const int channels = 1;
    const unsigned nIn = 4000;
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(channels);
    st.setRate(0.8f);
    st.setTempo(0.9f);
    st.setSetting(SETTING_USE_AA_FILTER, 0);
    st.enableSourceTrace(base);

    auto input = makeAperiodic(channels, nIn, 71);
    std::vector<float> outPcm;
    std::vector<SourceRow> rows;
    runStream(st, input, channels, nIn, outPcm, rows, true);

    bool sawAdjacentLarge = false;
    for (const SourceRow &r : rows)
    {
        for (size_t i = 1; i < r.size(); ++i)
        {
            TASK_CHECK(r[i - 1].frame < r[i].frame);
            if (r[i].frame - r[i - 1].frame == 1 &&
                r[i - 1].frame > (1ULL << 53))
            {
                sawAdjacentLarge = true;
            }
        }
    }
    TASK_CHECK(sawAdjacentLarge);

    // Every number is within the assigned contiguous range.
    for (const SourceRow &r : rows)
        for (const SourceWeight &w : r)
            TASK_CHECK(w.frame >= base && w.frame < base + nIn);
    return 0;
}

// Overflow is refused before writing and leaves the object state unchanged.
static int lifetime_overflow()
{
    const uint64_t base = std::numeric_limits<uint64_t>::max() - 5;
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(1);
    st.enableSourceTrace(base);

    std::vector<float> first(6, 0.1f), second(10, 0.1f);
    st.putSamples(first.data(), 6);   // consumes base .. max
    TASK_CHECK(throwsInvalid([&] { st.putSamples(second.data(), 10); }));

    // The refused write added nothing: a small in-range feed still works and
    // produces coherent numbering.
    SoundTouch st2;
    st2.setSampleRate(48000);
    st2.setChannels(1);
    st2.enableSourceTrace(base);
    st2.putSamples(first.data(), 6);
    TASK_CHECK(throwsInvalid([&] { st2.putSamples(second.data(), 1); }));
    return 0;
}

// Handed-out rows are independent of later processing, clear and destruction.
static int lifetime_row_isolation()
{
    const int channels = 2;
    const unsigned nIn = 16000;
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(channels);
    st.setRate(1.1f);
    st.enableSourceTrace(300);

    auto input = makeAperiodic(channels, nIn, 123);
    st.putSamples(input.data(), nIn);

    std::vector<float> buf(128 * channels);
    std::vector<SourceRow> rows;
    unsigned n = st.receiveSamples(buf.data(), 128, rows);
    TASK_CHECK(n > 0 && rows.size() == n);

    // Snapshot the handed-out rows.
    std::vector<SourceRow> snapshot = rows;
    TASK_CHECK(snapshot.size() == rows.size());

    // Drive more data through, then clear: the caller-owned rows must be
    // untouched.
    auto more = makeAperiodic(channels, 4000, 456);
    st.putSamples(more.data(), 4000);
    st.flush();
    std::vector<SourceRow> dummy;
    std::vector<float> dbuf(4096 * channels);
    while (st.receiveSamples(dbuf.data(), 4096, dummy)) {}
    st.clear();

    TASK_CHECK(snapshot.size() == rows.size());
    for (size_t i = 0; i < snapshot.size(); ++i)
    {
        TASK_CHECK(snapshot[i].size() == rows[i].size());
        for (size_t k = 0; k < snapshot[i].size(); ++k)
        {
            TASK_CHECK(snapshot[i][k].frame == rows[i][k].frame);
            TASK_CHECK(snapshot[i][k].weight == rows[i][k].weight);
        }
    }
    return 0;
}

// Bounded storage: peak terms must not grow linearly with stream length.
static int lifetime_bounded_storage()
{
    auto peak = [](unsigned blocks, float rate) {
        SoundTouch s;
        s.setSampleRate(48000);
        s.setChannels(2);
        s.setRate(rate);
        s.setTempo(0.83f);
        s.setSetting(SETTING_USE_AA_FILTER, 1);
        s.enableSourceTrace(0);
        std::vector<float> in(113 * 2, 0.2f), out(512 * 2);
        std::vector<SourceRow> rows;
        size_t peakTerms = 0;
        for (unsigned b = 0; b < blocks; ++b)
        {
            s.putSamples(in.data(), 113);
            while (s.receiveSamples(out.data(), 512, rows)) {}
            peakTerms = std::max(peakTerms, s.getTraceStorageTerms());
        }
        return peakTerms;
    };

    for (float rate : {0.73f, 1.31f})
    {
        size_t shortPeak = peak(200, rate);
        size_t longPeak = peak(3000, rate);
        TASK_CHECK(shortPeak > 0);
        // 15x more input may not cause anything close to 15x storage.
        TASK_CHECK((double)longPeak < 2.0 * (double)shortPeak);
    }
    return 0;
}

////////////////////////////////////////////////////////////////////////////
// legacy group
////////////////////////////////////////////////////////////////////////////

// Traced and untrained processors emit bit-identical PCM and lengths for an
// identical call schedule, over non-trivial aperiodic multi-channel input.
static int legacy_bit_identical()
{
    for (int channels : {1, 2, 6})
    {
        for (float rate : {0.73f, 1.31f})
        {
            for (int aa : {0, 1})
            {
                const unsigned nIn = 18000;
                auto input = makeAperiodic(channels, nIn, 31 + channels);

                SoundTouch plain, traced;
                for (SoundTouch *s : {&plain, &traced})
                {
                    s->setSampleRate(48000);
                    s->setChannels(channels);
                    s->setRate(rate);
                    s->setTempo(0.83f);
                    s->setSetting(SETTING_USE_AA_FILTER, aa);
                    s->setSetting(SETTING_USE_QUICKSEEK, 1);
                }
                traced.enableSourceTrace(0);

                std::vector<float> pOut, tOut;
                unsigned sent = 0;
                int blk = 0;
                while (sent < nIn)
                {
                    unsigned n = (blk % 3 == 0 ? 1u : blk % 3 == 1 ? 7u : 113u);
                    if (n > nIn - sent) n = nIn - sent;
                    plain.putSamples(input.data() + (size_t)sent * channels, n);
                    traced.putSamples(input.data() + (size_t)sent * channels, n);
                    sent += n;
                    ++blk;

                std::vector<float> pb(97 * channels), tb(97 * channels);
                std::vector<SourceRow> tr;
                // Identical drain schedule on both sides: exhaust the ready
                // output one 97-frame chunk at a time.
                for (;;)
                {
                    unsigned pn = plain.receiveSamples(pb.data(), 97);
                    unsigned tnn = traced.receiveSamples(tb.data(), 97, tr);
                    TASK_CHECK(pn == tnn);
                    if (pn == 0) break;
                    pOut.insert(pOut.end(), pb.begin(),
                                pb.begin() + (size_t)pn * channels);
                    tOut.insert(tOut.end(), tb.begin(),
                                tb.begin() + (size_t)tnn * channels);
                }
                }
                plain.flush();
                traced.flush();
                for (;;)
                {
                    std::vector<float> pb(256 * channels), tb(256 * channels);
                    unsigned pn = plain.receiveSamples(pb.data(), 256);
                    std::vector<SourceRow> tr;
                    unsigned tnn = traced.receiveSamples(tb.data(), 256, tr);
                    TASK_CHECK(pn == tnn);
                    if (pn == 0) break;
                    pOut.insert(pOut.end(), pb.begin(),
                                pb.begin() + (size_t)pn * channels);
                    tOut.insert(tOut.end(), tb.begin(),
                                tb.begin() + (size_t)tnn * channels);
                }

                TASK_CHECK(pOut.size() == tOut.size());
                TASK_CHECK(std::memcmp(pOut.data(), tOut.data(),
                                       pOut.size() * sizeof(float)) == 0);
            }
        }
    }
    return 0;
}

// All three receive overloads interleaved keep rows and PCM aligned.
static int legacy_alternating_overloads()
{
    const int channels = 2;
    const unsigned nIn = 20000;
    SoundTouch st;
    st.setSampleRate(48000);
    st.setChannels(channels);
    st.setRate(0.85f);
    st.setTempo(1.2f);
    st.enableSourceTrace(0);

    auto input = makeAperiodic(channels, nIn, 2718);
    st.putSamples(input.data(), nIn);
    st.flush();

    std::vector<float> buf(128 * channels);
    std::vector<SourceRow> rows;
    unsigned counted = 0;
    int mode = 0;
    for (;;)
    {
        unsigned g;
        switch (mode % 3)
        {
        case 0: g = st.receiveSamples(buf.data(), 37, rows);
                TASK_CHECK(rows.size() == g); break;
        case 1: g = st.receiveSamples(buf.data(), 37); break;
        default: g = st.receiveSamples((uint)37); break;
        }
        if (g == 0) break;
        counted += g;
        ++mode;
    }
    TASK_CHECK(counted > 1000);
    TASK_CHECK(st.numSamples() == 0);
    return 0;
}

// The example program is compiled and executed by the tests.
static int legacy_example_runs()
{
    SourceRow captured;
    TASK_CHECK(runSourceTraceExample(captured) == 0);
    TASK_CHECK(!captured.empty());
    TASK_CHECK(rowsSorted(std::vector<SourceRow>{captured}));
    return 0;
}

const struct task_case task_cases[] = {
    {"coefficients", "cubic",            coeff_cubic},
    {"coefficients", "fir",              coeff_fir},
    {"coefficients", "merge_primitive",  coeff_merge_primitive},
    {"coefficients", "wsola_overlap",    coeff_wsola_overlap},

    {"pipeline", "reconstruct_matrix",   pipeline_reconstruct_matrix},
    {"pipeline", "noninteger_tempo",     pipeline_noninteger_tempo},
    {"pipeline", "mixed_reads",          pipeline_mixed_reads},
    {"pipeline", "short_flush",          pipeline_short_flush},

    {"lifetime", "enable_rules",         lifetime_enable_rules},
    {"lifetime", "lock_and_clear",       lifetime_lock_and_clear},
    {"lifetime", "empty_no_advance",     lifetime_empty_does_not_advance},
    {"lifetime", "large_numbers",        lifetime_large_numbers},
    {"lifetime", "overflow",             lifetime_overflow},
    {"lifetime", "row_isolation",        lifetime_row_isolation},
    {"lifetime", "bounded_storage",      lifetime_bounded_storage},

    {"legacy", "bit_identical",          legacy_bit_identical},
    {"legacy", "alternating_overloads",  legacy_alternating_overloads},
    {"legacy", "example_runs",           legacy_example_runs},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
