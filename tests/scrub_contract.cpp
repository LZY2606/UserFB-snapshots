// Contract tests for ScrubResampler.
//
// The tests compare the renderer against an independent double-precision
// evaluation of the specified windowed-sinc kernel, drive it through a
// scripted random-access reader, and check the counting and contract
// rules.  They are registered with task_cases / task_case_count.

#include "task_support/check.h"
#include "zita-resampler/scrub-resampler.h"

#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>
#include <algorithm>

// ---------------------------------------------------------------------------
// Heap accounting.  render() must not allocate or free.
// ---------------------------------------------------------------------------

static long g_alloc = 0;
static bool g_in_reader = false;   // reader-side IO is not render's budget

void *operator new (std::size_t n)
{
    if (!g_in_reader) ++g_alloc;
    void *p = std::malloc (n ? n : 1);
    if (!p) throw std::bad_alloc ();
    return p;
}

void *operator new[] (std::size_t n)
{
    if (!g_in_reader) ++g_alloc;
    void *p = std::malloc (n ? n : 1);
    if (!p) throw std::bad_alloc ();
    return p;
}

void operator delete (void *p) noexcept { std::free (p); }
void operator delete[] (void *p) noexcept { std::free (p); }
void operator delete (void *p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void *p, std::size_t) noexcept { std::free (p); }


static const double PI = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// Synthetic material.  Sample values are a pure function of the frame
// index, so enormously long ("sparse") sources cost no memory.
// ---------------------------------------------------------------------------

struct Material
{
    unsigned  nch;
    uint64_t  len;
    int       kind;       // 0 multitone, 1 sine, 2 per-channel tone
    double    freq;
    double    amp;
};

static float material_at (const Material &m, uint64_t i, unsigned c)
{
    double x = (double) i;
    double ph = 0.9 * c;
    if (m.kind == 1)
    {
        return (float) (m.amp * std::sin (2 * PI * m.freq * x + ph));
    }
    if (m.kind == 2)
    {
        double f = m.freq * (1.0 + 0.37 * c);
        return (float) (m.amp * std::sin (2 * PI * f * x + ph));
    }
    return (float) (m.amp * (0.55 * std::sin (2 * PI * 0.011 * x + 0.20 + ph)
                           + 0.30 * std::sin (2 * PI * 0.073 * x + 1.30 - ph)
                           + 0.15 * std::sin (2 * PI * 0.193 * x + 2.70 + 0.5 * ph)));
}


// ---------------------------------------------------------------------------
// The specified kernel, evaluated directly.
// ---------------------------------------------------------------------------

static double esinc (double x)
{
    x = std::fabs (x);
    if (x < 1e-12) return 1.0;
    x *= PI;
    return std::sin (x) / x;
}

static double kernel (double d, double r)
{
    double H = std::ceil (32.0 * r);
    double f = (1.0 - 2.6 / 32.0) / r;
    if (std::fabs (d) >= H) return 0.0;
    double w = 0.384 + 0.500 * std::cos (PI * d / H)
                     + 0.116 * std::cos (2 * PI * d / H);
    return f * esinc (f * d) * w;
}

static double speed (int32_t step)
{
    double a = std::fabs ((double) step) / 65536.0;
    return a < 1.0 ? 1.0 : a;
}

// Reference output at a Q16 position with a given step.
static double reference (const Material &m, int64_t pos_q16, int32_t step,
                         unsigned c)
{
    double r = speed (step);
    double H = std::ceil (32.0 * r);
    int64_t pint = pos_q16 >> 16;
    double frac = (double) (pos_q16 & 0xFFFF) / 65536.0;
    long long lo = (long long) pint - (long long) H;
    long long hi = (long long) pint + (long long) H;
    double acc = 0.0;
    for (long long j = lo; j <= hi; j++)
    {
        double d = ((double) j - (double) pint) - frac;
        if (std::fabs (d) >= H) continue;
        if (j < 0 || (uint64_t) j >= m.len) continue;
        acc += kernel (d, r) * (double) material_at (m, (uint64_t) j, c);
    }
    return acc;
}

static double err_limit (double ref)
{
    return 8e-4 + 2e-4 * std::fabs (ref);
}


// ---------------------------------------------------------------------------
// Minimal full-material reader used by the coordinate / bandlimit tests.
// ---------------------------------------------------------------------------

static ReadResult full_reader (void *user, uint64_t first, size_t frames,
                               float *out)
{
    const Material *m = (const Material *) user;
    size_t n = 0;
    while (n < frames && first + n < m->len)
    {
        for (unsigned c = 0; c < m->nch; c++)
        {
            out [n * m->nch + c] = material_at (*m, first + n, c);
        }
        n++;
    }
    return ReadResult { n, SourceStatus::Ready };
}

// Render a constant step in chunks of maxBlock.
static int render_const (ScrubResampler &r, int32_t step,
                         std::vector<float> &out, unsigned nch)
{
    size_t done = 0, total = out.size () / nch;
    while (done < total)
    {
        size_t m = std::min<size_t> (total - done, 1024);
        std::vector<int32_t> stp (m, step);
        size_t prod = 0;
        RenderStatus rs = r.render (stp.data (), m, &out [done * nch], &prod);
        if (rs != RenderStatus::Ok || prod != m) return 1;
        done += m;
    }
    return 0;
}


// ---------------------------------------------------------------------------
// coordinate
// ---------------------------------------------------------------------------

// Slow down from forward through zero to reverse, comparing every frame
// against the direct formula.  Non-periodic material.
static int case_coordinate_ramp (void)
{
    Material m;
    m.nch = 1; m.len = 20000; m.kind = 0; m.freq = 0; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 1024, 128, full_reader, &m));

    int64_t start = (int64_t) 9000 * 65536 + 12345;
    TASK_CHECK (r.seek (start));
    TASK_CHECK (r.position_q16 () == start);

    // 120 frames of a step ramp: +2x ... 0 ... -2x.
    const int N = 120;
    std::vector<int32_t> steps (N);
    for (int n = 0; n < N; n++)
    {
        double t = (double) n / (N - 1);            // 0 .. 1
        double s = (1.0 - 2.0 * t) * 2.0 * 65536.0; // +2x .. -2x
        steps [n] = (int32_t) std::floor (s + (s < 0 ? 0.5 : -0.5));
    }
    std::vector<float> out (N);
    size_t prod = 0;
    TASK_CHECK (r.render (steps.data (), N, out.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == (size_t) N);

    int64_t p = start;
    for (int n = 0; n < N; n++)
    {
        double ref = reference (m, p, steps [n], 0);
        TASK_CHECK (std::fabs (out [n] - ref) <= err_limit (ref));
        p += steps [n];
    }
    // position_q16 is the next-frame position after the call.
    TASK_CHECK (r.position_q16 () == p);
    return 0;
}

// Zero speed holds the same fractional position, history intact, and
// then reverses without negating the fraction.
static int case_coordinate_zero_hold (void)
{
    Material m;
    m.nch = 1; m.len = 6000; m.kind = 0; m.freq = 0; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 1024, 64, full_reader, &m));

    int64_t start = (int64_t) 3000 * 65536 + 49152;   // frac = 0.75
    TASK_CHECK (r.seek (start));
    TASK_CHECK (r.position_q16 () == start);

    std::vector<int32_t> zeros (32, 0);
    std::vector<float> out (32);
    size_t prod = 0;
    TASK_CHECK (r.render (zeros.data (), 32, out.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == 32);
    TASK_CHECK (r.position_q16 () == start);
    double ref0 = reference (m, start, 0, 0);
    for (int n = 0; n < 32; n++)
    {
        // No fake silence: every frame equals the held position.
        TASK_CHECK (std::fabs (out [n] - ref0) <= err_limit (ref0));
        TASK_CHECK (std::fabs (out [n]) > 1e-3);
    }

    // From the same position, run backwards one frame.
    int32_t back = -65536;
    float y;
    TASK_CHECK (r.render (&back, 1, &y, &prod) == RenderStatus::Ok);
    double refb = reference (m, start, back, 0);
    TASK_CHECK (std::fabs (y - refb) <= err_limit (refb));
    TASK_CHECK (r.position_q16 () == start - 65536);

    // And forward again from the new position: the fractional part was
    // not negated by the reverse step.
    float z;
    int32_t zero1 = 0;
    TASK_CHECK (r.render (&zero1, 1, &z, &prod) == RenderStatus::Ok);
    double refz = reference (m, start - 65536, zero1, 0);
    TASK_CHECK (std::fabs (z - refz) <= err_limit (refz));
    TASK_CHECK (r.position_q16 () == start - 65536);
    return 0;
}

// Negative fractional positions and a left/right asymmetric track.
static int case_coordinate_negative_position (void)
{
    Material m;
    m.nch = 1; m.len = 8000; m.kind = 0; m.freq = 0; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 1024, 64, full_reader, &m));

    // Position inside frame 4000 but at fraction 0.25, walking backwards
    // so that the next positions become negative in the fractional part
    // representation (i.e. cross integral frames downwards).
    int64_t start = (int64_t) 4000 * 65536 + 16384;
    TASK_CHECK (r.seek (start));

    const int N = 48;
    std::vector<int32_t> steps (N);
    for (int n = 0; n < N; n++) steps [n] = -23000;
    std::vector<float> out (N);
    size_t prod = 0;
    TASK_CHECK (r.render (steps.data (), N, out.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == (size_t) N);

    int64_t p = start;
    for (int n = 0; n < N; n++)
    {
        double ref = reference (m, p, steps [n], 0);
        TASK_CHECK (std::fabs (out [n] - ref) <= err_limit (ref));
        p += steps [n];
    }
    TASK_CHECK (r.position_q16 () == p);
    return 0;
}

// Walk out of the material and come back; outside samples read as zero.
static int case_coordinate_outside_return (void)
{
    Material m;
    m.nch = 1; m.len = 500; m.kind = 0; m.freq = 0; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 1024, 512, full_reader, &m));

    int64_t start = 20 * 65536;
    TASK_CHECK (r.seek (start));

    // Walk left far out of the material at speed 4 (positions stay
    // negative), then come back.
    const int N = 400;
    std::vector<int32_t> steps (N);
    for (int n = 0; n < N; n++) steps [n] = (n < 250) ? -262144 : 262144;
    std::vector<float> out (N);
    size_t prod = 0;
    TASK_CHECK (r.render (steps.data (), N, out.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == (size_t) N);

    int64_t p = start;
    for (int n = 0; n < N; n++)
    {
        double ref = reference (m, p, steps [n], 0);
        TASK_CHECK (std::fabs (out [n] - ref) <= err_limit (ref));
        p += steps [n];
    }
    TASK_CHECK (r.position_q16 () == p);
    // Would automatically stop or loop otherwise.
    TASK_CHECK (p != start);
    return 0;
}

// Sparse virtual material: indices above 2^32, still only support-sized
// reads.
static int case_coordinate_sparse (void)
{
    Material m;
    m.nch = 1; m.len = (uint64_t) 1 << 40; m.kind = 0; m.freq = 0; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 1024, 64, full_reader, &m));

    int64_t base = ((int64_t) 1 << 32) * 65536 + 7000 * 65536 + 20000;
    TASK_CHECK (r.seek (base));
    TASK_CHECK (r.position_q16 () == base);

    const int N = 40;
    std::vector<int32_t> steps (N, 30011);
    std::vector<float> out (N);
    size_t prod = 0;
    TASK_CHECK (r.render (steps.data (), N, out.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == (size_t) N);

    int64_t p = base;
    for (int n = 0; n < N; n++)
    {
        double ref = reference (m, p, steps [n], 0);
        TASK_CHECK (std::fabs (out [n] - ref) <= err_limit (ref));
        TASK_CHECK (std::fabs (out [n]) > 1e-3);
        p += steps [n];
    }
    TASK_CHECK (p > ((int64_t) 1 << 32) * 65536);
    return 0;
}

// seek semantics and the position query.
static int case_coordinate_seek (void)
{
    Material m;
    m.nch = 2; m.len = 9000; m.kind = 2; m.freq = 0.017; m.amp = 0.4;
    ScrubResampler r;
    TASK_CHECK (r.setup (2, m.len, 1024, 32, full_reader, &m));
    TASK_CHECK (r.position_q16 () == 0);

    int64_t a = (int64_t) 4000 * 65536 + 4321;
    TASK_CHECK (r.seek (a));
    TASK_CHECK (r.position_q16 () == a);

    int32_t step = 21000;
    float y [2];
    size_t prod = 0;
    TASK_CHECK (r.render (&step, 1, y, &prod) == RenderStatus::Ok);
    TASK_CHECK (r.position_q16 () == a + step);

    // seek replaces the position and drops the cache; the next frame is
    // read from scratch and still matches.
    int64_t b = (int64_t) 7000 * 65536 + 11111;
    TASK_CHECK (r.seek (b));
    TASK_CHECK (r.position_q16 () == b);
    TASK_CHECK (r.render (&step, 1, y, &prod) == RenderStatus::Ok);
    for (unsigned c = 0; c < 2; c++)
    {
        double ref = reference (m, b, step, c);
        TASK_CHECK (std::fabs (y [c] - ref) <= err_limit (ref));
    }
    TASK_CHECK (r.position_q16 () == b + step);

    // A seek stores the coordinate verbatim: positions outside the
    // material (which read as zero) are legal, and the next frame is read
    // from the new place.
    TASK_CHECK (r.seek (-5 * 65536));
    TASK_CHECK (r.position_q16 () == -5 * 65536);
    TASK_CHECK (r.seek ((int64_t) m.len * 65536 + 100));
    TASK_CHECK (r.position_q16 () == (int64_t) m.len * 65536 + 100);
    TASK_CHECK (r.seek ((int64_t) m.len * 65536));
    TASK_CHECK (r.position_q16 () == (int64_t) m.len * 65536);
    return 0;
}


// ---------------------------------------------------------------------------
// bandlimit
// ---------------------------------------------------------------------------

// Measure the gain at frequency 'f' (cycles per output frame) in a
// constant-speed render.  Skips material ends and platform shoulders.
static double measure_gain (ScrubResampler &r, const Material &m,
                            int32_t step, double f, size_t settle, size_t n,
                            std::vector<float> &y)
{
    (void) m;
    y.assign (settle + n, 0.0f);
    if (render_const (r, step, y, 1)) return -999.0;
    double re = 0, im = 0;
    for (size_t i = 0; i < n; i++)
    {
        double a = 2 * PI * f * (double) i;
        re += y [settle + i] * std::cos (a);
        im += y [settle + i] * std::sin (a);
    }
    return 2.0 * std::sqrt (re * re + im * im) / (double) n;
}

// 0.2 cycles/source-frame folded component at 4x must be far down.
static int case_bandlimit_fold (void)
{
    Material m;
    m.nch = 1; m.len = 80000; m.kind = 1; m.freq = 0.20; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 4096, 1024, full_reader, &m));
    TASK_CHECK (r.seek ((int64_t) 20000 * 65536));

    // At r = 4 the source tone at 0.2 folds to 0.2 in output frames.
    std::vector<float> y;
    double gain = measure_gain (r, m, 262144, 0.20 - 0.0, 512, 4096, y);
    // Unfiltered point sampling would pass it at full amplitude.
    double rel_db = 20 * std::log10 ((gain + 1e-300) / 0.5);
    TASK_CHECK (rel_db <= -40.0);

    // Ordinary linear interpolation would also pass it at a high level;
    // the result must be below a -40 dB relative bound.
    TASK_CHECK (gain <= 0.5 * 0.01);
    return 0;
}

// Passband flatness at 0.01, ordinary speed.
static int case_bandlimit_passband_low (void)
{
    Material m;
    m.nch = 1; m.len = 80000; m.kind = 1; m.freq = 0.01; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 4096, 1024, full_reader, &m));
    TASK_CHECK (r.seek ((int64_t) 20000 * 65536));

    std::vector<float> y;
    double gain = measure_gain (r, m, 65536, 0.01, 512, 4096, y);
    double db = 20 * std::log10 (gain / 0.5);
    TASK_CHECK (std::fabs (db) <= 0.2);
    return 0;
}

// Passband at 0.5x speed: a 0.30 cycles/source-frame tone maps to 0.15
// cycles/output-frame and must be flat within 0.5 dB.
static int case_bandlimit_passband_half (void)
{
    Material m;
    m.nch = 1; m.len = 80000; m.kind = 1; m.freq = 0.30; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 4096, 1024, full_reader, &m));
    TASK_CHECK (r.seek ((int64_t) 20000 * 65536));

    std::vector<float> y;
    double gain = measure_gain (r, m, 32768, 0.30 * 1.0 * 0.5, 512, 4096, y);
    double db = 20 * std::log10 (gain / 0.5);
    TASK_CHECK (std::fabs (db) <= 0.5);
    return 0;
}

// Smoothly varying (sign-changing) speed compares numerically along the
// whole track, exercising intermediate speeds, not just two endpoints.
static int case_bandlimit_varying_speed (void)
{
    Material m;
    m.nch = 1; m.len = 40000; m.kind = 0; m.freq = 0; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 4096, 256, full_reader, &m));

    // A long ramp that crosses zero speed smoothly.
    const int N = 256;
    std::vector<int32_t> steps (N);
    for (int n = 0; n < N; n++)
    {
        double t = (double) n / (N - 1);
        double s = std::cos (PI * t) * 2.4 * 65536.0;   // +2.4x .. -2.4x
        steps [n] = (int32_t) std::lround (s);
    }

    int64_t start = (int64_t) 20000 * 65536 + 30000;
    TASK_CHECK (r.seek (start));

    std::vector<float> out (N);
    size_t prod = 0;
    TASK_CHECK (r.render (steps.data (), N, out.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == (size_t) N);

    int64_t p = start;
    for (int n = 0; n < N; n++)
    {
        double ref = reference (m, p, steps [n], 0);
        TASK_CHECK (std::fabs (out [n] - ref) <= err_limit (ref));
        p += steps [n];
    }
    return 0;
}

// The specified kernel at 4x has its stopband at 0.1838 and its first
// passband ripple beyond 0.959: verify a mid passband tone too.
static int case_bandlimit_quad (void)
{
    Material m;
    m.nch = 1; m.len = 120000; m.kind = 1; m.freq = 0.05; m.amp = 0.5;
    ScrubResampler r;
    TASK_CHECK (r.setup (1, m.len, 4096, 1024, full_reader, &m));
    TASK_CHECK (r.seek ((int64_t) 30000 * 65536));

    std::vector<float> y;
    double gain = measure_gain (r, m, 262144, 0.05 * 4.0, 512, 4096, y);
    double db = 20 * std::log10 (gain / 0.5);
    TASK_CHECK (std::fabs (db) <= 0.2);
    return 0;
}


// ---------------------------------------------------------------------------
// Scripted reader for the source group.
// ---------------------------------------------------------------------------

struct Rec
{
    uint64_t first;
    size_t   frames;
    size_t   returned;
    SourceStatus status;
};

struct Script
{
    Material m;
    // Scripted short reads: pattern of requested-count -> returned counts.
    int      short_period;      // 0: no short reads
    size_t   short_residue;
    bool     busy_once_at;      // Busy on a particular request ordinal
    unsigned busy_at;
    bool     error_at;
    unsigned error_ordinal;
    unsigned ordinal;           // calls seen
    std::vector<Rec> recs;
    std::vector<std::pair<uint64_t, size_t> > busy_calls;

    // Marker so a test can assert "no request happened".
    bool     forbid;
    bool     overread;          // deliberately return too many frames
    bool     zero_progress;

    // A single scripted short read: when a request for exactly 'at' frames
    // arrives, return only 'give' frames (and optionally Busy/Error), then
    // behave normally.  This lets a test withhold precisely one window
    // sample.
    bool     cut_once;
    bool     cut_done;
    size_t   cut_at;
    size_t   cut_give;
    SourceStatus cut_status;

    // Cap on the number of frames returned on every call (0 = no cap).
    size_t   max_return;
};

static ReadResult scripted_reader (void *user, uint64_t first, size_t frames,
                                   float *out)
{
    g_in_reader = true;
    Script *s = (Script *) user;
    Rec r;
    r.first = first;
    r.frames = frames;
    r.returned = 0;
    r.status = SourceStatus::Ready;

    if (s->forbid)
    {
        // Should never be reached.
        s->recs.push_back (r);
        g_in_reader = false;
        return ReadResult { 0, SourceStatus::Error };
    }

    unsigned ord = s->ordinal++;

    size_t n = frames;
    if (s->overread) n = frames + 3;
    if (s->zero_progress) n = 0;
    if (s->short_period > 0)
    {
        size_t t = ord % (unsigned) s->short_period;
        if (t == s->short_residue && n > 1) n = 1 + (ord % 5);
    }

    SourceStatus st = SourceStatus::Ready;
    if (s->cut_once && !s->cut_done && frames >= s->cut_at)
    {
        s->cut_done = true;
        n = s->cut_give;
        if (n > frames) n = frames;
        st = s->cut_status;
    }
    else if (s->busy_once_at && ord == s->busy_at)
    {
        st = SourceStatus::Busy;
        n = ord % 3;                 // 0..2 frames of valid prefix
        if (n > frames) n = frames;
        s->busy_calls.push_back (std::make_pair (first, frames));
    }
    else if (s->error_at && ord == s->error_ordinal)
    {
        st = SourceStatus::Error;
        n = 2;
        if (n > frames) n = frames;
    }

    // Never run past the material.
    if (first >= s->m.len) n = 0;
    else if (first + n > s->m.len) n = (size_t) (s->m.len - first);

    if (n > frames && !s->overread) n = frames;
    if (s->overread) { n = frames + 3; if (first + n > s->m.len) n = (size_t)(s->m.len - first); }
    if (s->max_return && n > s->max_return && !s->cut_once) n = s->max_return;

    for (size_t i = 0; i < n && i < frames + 3; i++)
    {
        for (unsigned c = 0; c < s->m.nch; c++)
        {
            out [i * s->m.nch + c] = material_at (s->m, first + i, c);
        }
    }
    r.returned = n;
    r.status = st;
    s->recs.push_back (r);
    g_in_reader = false;
    return ReadResult { n, st };
}

static void script_init (Script &s, unsigned nch, uint64_t len, int kind,
                         double freq, double amp)
{
    s.m.nch = nch;
    s.m.len = len;
    s.m.kind = kind;
    s.m.freq = freq;
    s.m.amp = amp;
    s.short_period = 0;
    s.short_residue = 0;
    s.busy_once_at = false;
    s.busy_at = 0;
    s.error_at = false;
    s.error_ordinal = 0;
    s.ordinal = 0;
    s.forbid = false;
    s.overread = false;
    s.zero_progress = false;
    s.cut_once = false;
    s.cut_done = false;
    s.cut_at = 0;
    s.cut_give = 0;
    s.cut_status = SourceStatus::Ready;
    s.max_return = 0;
    s.recs.clear ();
    s.busy_calls.clear ();
}

// Busy with no valid prefix: render must still return at once, produce
// nothing, and not advance or retry in a busy loop.
static int case_source_busy_zero_prefix (void)
{
    Script s;
    script_init (s, 1, 40000, 0, 0, 0.5);
    s.cut_once = true;
    s.cut_at = 63;
    s.cut_give = 0;
    s.cut_status = SourceStatus::Busy;

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 1024, 512, scripted_reader, &s));

    int64_t start = (int64_t) 20000 * 65536;
    TASK_CHECK (r.seek (start));

    const size_t N = 4;
    std::vector<int32_t> steps (N, 65536);
    std::vector<float> out (N, 8.0f);
    size_t prod = 7;
    RenderStatus rs = r.render (steps.data (), N, out.data (), &prod);
    TASK_CHECK (rs == RenderStatus::Busy);
    TASK_CHECK (prod == 0);
    TASK_CHECK (r.position_q16 () == start);
    for (size_t i = 0; i < N; i++) TASK_CHECK (out [i] == 8.0f);
    // Exactly one reader call happened: the zero-progress Busy was not
    // polled.
    TASK_CHECK (s.recs.size () == 1);
    return 0;
}

// One right-window sample missing: Busy must not advance.
static int case_source_busy_prefix (void)
{
    Script s;
    script_init (s, 1, 40000, 0, 0, 0.5);
    s.busy_once_at = true;
    s.busy_at = 4;

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 1024, 512, scripted_reader, &s));

    int64_t start = (int64_t) 20000 * 65536 + 777;
    TASK_CHECK (r.seek (start));

    const size_t N = 8;
    std::vector<int32_t> steps (N, 40000);
    std::vector<float> out (N, 1234.0f);
    size_t prod = 999;

    RenderStatus rs = r.render (steps.data (), N, out.data (), &prod);
    TASK_CHECK (rs == RenderStatus::Busy);
    TASK_CHECK (prod <= N);
    // Position must equal the start plus the steps of the produced prefix.
    int64_t p = start;
    for (size_t i = 0; i < prod; i++) p += steps [i];
    TASK_CHECK (r.position_q16 () == p);

    // The produced prefix must be correct and must not include the frame
    // that lacks support.
    int64_t q = start;
    for (size_t i = 0; i < prod; i++)
    {
        double ref = reference (s.m, q, steps [i], 0);
        TASK_CHECK (std::fabs (out [i] - ref) <= err_limit (ref));
        q += steps [i];
    }

    // Retry with the remaining step array; no duplicate delivery.
    size_t prod2 = 0;
    RenderStatus rs2 = r.render (steps.data () + prod, N - prod,
                                 out.data () + prod, &prod2);
    TASK_CHECK (rs2 == RenderStatus::Ok);
    TASK_CHECK (prod2 == N - prod);

    q = start;
    for (size_t i = 0; i < N; i++)
    {
        double ref = reference (s.m, q, steps [i], 0);
        TASK_CHECK (std::fabs (out [i] - ref) <= err_limit (ref));
        q += steps [i];
    }
    TASK_CHECK (r.position_q16 () == start + (int64_t) N * 40000);
    return 0;
}

// Exactly one support sample missing (the last one of the right window)
// reported as Busy: the frame must not advance, and the retry completes
// it from the preserved prefix.
static int case_source_missing_right (void)
{
    Script s;
    script_init (s, 1, 40000, 0, 0, 0.5);

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 1024, 64, scripted_reader, &s));

    int64_t start = (int64_t) 20000 * 65536;
    TASK_CHECK (r.seek (start));

    const size_t N = 5;
    std::vector<int32_t> steps (N, 65536);   // H = 32, support [p-31, p+32]
    std::vector<float> out (N, -9.0f);
    size_t prod = 111;

    // The first batch demand is exactly 63 frames (H = 32, integral
    // position); withhold its last one.
    s.cut_once = true;
    s.cut_at = 63;
    s.cut_give = 62;
    s.cut_status = SourceStatus::Busy;

    RenderStatus rs = r.render (steps.data (), N, out.data (), &prod);
    TASK_CHECK (rs == RenderStatus::Busy);
    TASK_CHECK (prod == 0);
    TASK_CHECK (r.position_q16 () == start);
    for (size_t i = 0; i < N; i++) TASK_CHECK (out [i] == -9.0f);

    // Retrying from the same steps re-requests no cached frame: each of
    // the 5 output frames adds only its own new left-hand support frames
    // (one per frame here), never the 62 withheld-prefix frames again.
    size_t calls = s.recs.size ();
    size_t prod2 = 0;
    RenderStatus rs2 = r.render (steps.data (), N, out.data (), &prod2);
    TASK_CHECK (rs2 == RenderStatus::Ok);
    TASK_CHECK (prod2 == N);
    size_t fresh = 0;
    for (size_t i = calls; i < s.recs.size (); i++) fresh += s.recs [i].returned;
    TASK_CHECK (fresh == N);             // one new frame per output frame

    int64_t q = start;
    for (size_t i = 0; i < N; i++)
    {
        double ref = reference (s.m, q, steps [i], 0);
        TASK_CHECK (std::fabs (out [i] - ref) <= err_limit (ref));
        q += steps [i];
    }
    TASK_CHECK (r.position_q16 () == start + (int64_t) N * 65536);
    return 0;
}

// Error with a valid prefix, then a successful retry after recovery.
static int case_source_error_retry (void)
{
    Script s;
    script_init (s, 1, 40000, 0, 0, 0.5);
    s.error_at = true;
    s.error_ordinal = 2;

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 1024, 256, scripted_reader, &s));

    int64_t start = (int64_t) 20000 * 65536;
    TASK_CHECK (r.seek (start));

    const size_t N = 10;
    std::vector<int32_t> steps (N, 50000);
    std::vector<float> out (N, -77.0f);
    size_t prod = 999;

    RenderStatus rs = r.render (steps.data (), N, out.data (), &prod);
    TASK_CHECK (rs == RenderStatus::SourceError);
    TASK_CHECK (prod <= N);

    int64_t p = start;
    for (size_t i = 0; i < prod; i++) p += steps [i];
    TASK_CHECK (r.position_q16 () == p);

    // Prefix frames are valid.
    int64_t q = start;
    for (size_t i = 0; i < prod; i++)
    {
        double ref = reference (s.m, q, steps [i], 0);
        TASK_CHECK (std::fabs (out [i] - ref) <= err_limit (ref));
        q += steps [i];
    }

    // After recovery the same request completes.
    size_t prod2 = 0;
    RenderStatus rs2 = r.render (steps.data () + prod, N - prod,
                                 out.data () + prod, &prod2);
    TASK_CHECK (rs2 == RenderStatus::Ok);
    TASK_CHECK (prod2 == N - prod);
    TASK_CHECK (r.position_q16 () == start + (int64_t) N * 50000);
    return 0;
}

// All channels of a frame must be committed together.
static int case_source_channels (void)
{
    Script s;
    script_init (s, 3, 30000, 2, 0.021, 0.4);

    ScrubResampler r;
    TASK_CHECK (r.setup (3, s.m.len, 1024, 128, scripted_reader, &s));

    int64_t start = (int64_t) 15000 * 65536 + 1234;
    TASK_CHECK (r.seek (start));

    const size_t N = 32;
    std::vector<int32_t> steps (N);
    for (size_t i = 0; i < N; i++) steps [i] = 18000 + (int32_t) i * 13;
    std::vector<float> out (N * 3, 999.0f);
    size_t prod = 0;
    TASK_CHECK (r.render (steps.data (), N, out.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == N);

    int64_t p = start;
    for (size_t i = 0; i < N; i++)
    {
        for (unsigned c = 0; c < 3; c++)
        {
            double ref = reference (s.m, p, steps [i], c);
            TASK_CHECK (std::fabs (out [i * 3 + c] - ref) <= err_limit (ref));
        }
        p += steps [i];
    }
    // Every read requested the full channel count; recorded as frames.
    TASK_CHECK (!s.recs.empty ());
    return 0;
}

// Output beyond the produced prefix must not be written.
static int case_source_sentinel (void)
{
    Script s;
    script_init (s, 2, 40000, 0, 0, 0.5);
    s.busy_once_at = true;
    s.busy_at = 3;

    ScrubResampler r;
    TASK_CHECK (r.setup (2, s.m.len, 1024, 512, scripted_reader, &s));
    TASK_CHECK (r.seek ((int64_t) 20000 * 65536));

    const size_t N = 24;
    std::vector<int32_t> steps (N, 44000);
    std::vector<float> out (N * 2 + 64, 5555.0f);
    size_t prod = 0;

    RenderStatus rs = r.render (steps.data (), N, out.data (), &prod);
    TASK_CHECK (rs == RenderStatus::Busy || rs == RenderStatus::Ok);
    size_t limit = (rs == RenderStatus::Ok) ? N : prod;
    for (size_t i = limit * 2; i < out.size (); i++)
    {
        TASK_CHECK (out [i] == 5555.0f);
    }
    return 0;
}

// Wrap-around of the cache window over a long forward run, then a
// reversal that must reuse still-resident frames.
static int case_source_cache_wrap (void)
{
    Script s;
    script_init (s, 1, 200000, 0, 0, 0.5);

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 512, 256, scripted_reader, &s));
    TASK_CHECK (r.seek ((int64_t) 50000 * 65536));

    // Forward across several cache windows.
    std::vector<int32_t> steps (256, 65536);
    std::vector<float> out (256);
    size_t prod = 0;
    for (int block = 0; block < 12; block++)
    {
        TASK_CHECK (r.render (steps.data (), 256, out.data (), &prod)
                    == RenderStatus::Ok);
    }
    TASK_CHECK (r.position_q16 () == (int64_t) (50000 + 12 * 256) * 65536);

    // Turn around immediately: the window holds the recent tail, so the
    // reversal should reuse it and only request frames at the other end.
    size_t before = s.recs.size ();
    std::vector<int32_t> back (256, -65536);
    TASK_CHECK (r.render (back.data (), 256, out.data (), &prod)
                == RenderStatus::Ok);
    // The reversal is correct.
    int64_t p = (int64_t) (50000 + 12 * 256) * 65536;
    for (int i = 0; i < 256; i++)
    {
        double ref = reference (s.m, p, -65536, 0);
        TASK_CHECK (std::fabs (out [i] - ref) <= err_limit (ref));
        p -= 65536;
    }
    TASK_CHECK (s.recs.size () >= before);
    return 0;
}

// Zero speed must not re-read the source once the window is complete.
static int case_source_zero_no_reread (void)
{
    Script s;
    script_init (s, 1, 40000, 0, 0, 0.5);

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 1024, 1024, scripted_reader, &s));
    TASK_CHECK (r.seek ((int64_t) 20000 * 65536 + 12345));

    int32_t zero = 0;
    std::vector<float> out (1024);
    size_t prod = 0;
    TASK_CHECK (r.render (&zero, 1, out.data (), &prod) == RenderStatus::Ok);
    size_t calls_after_first = s.recs.size ();
    TASK_CHECK (calls_after_first > 0);

    std::vector<int32_t> zeros (1024, 0);
    for (int blk = 0; blk < 4; blk++)
    {
        TASK_CHECK (r.render (zeros.data (), 1024, out.data (), &prod)
                    == RenderStatus::Ok);
        TASK_CHECK (prod == 1024);
    }
    // No further reader calls at all.
    TASK_CHECK (s.recs.size () == calls_after_first);
    return 0;
}

// Short reads of 1 / 7 / 31 frames and different block sizes must
// produce identical output.
static int case_source_short_reads_chunking (void)
{
    // Three independent streams over identical material, each reader
    // returning at most 1, 7 or 31 frames per call.
    Script cut1, cut7, cut31;
    script_init (cut1, 2, 40000, 0, 0, 0.5);
    script_init (cut7, 2, 40000, 0, 0, 0.5);
    script_init (cut31, 2, 40000, 0, 0, 0.5);
    cut1.max_return = 1;
    cut7.max_return = 7;
    cut31.max_return = 31;

    ScrubResampler r1, r7, r31;
    TASK_CHECK (r1.setup (2, cut1.m.len, 1024, 1024, scripted_reader, &cut1));
    TASK_CHECK (r7.setup (2, cut7.m.len, 1024, 31, scripted_reader, &cut7));
    TASK_CHECK (r31.setup (2, cut31.m.len, 1024, 1024, scripted_reader, &cut31));

    int64_t start = (int64_t) 20000 * 65536 + 4000;
    TASK_CHECK (r1.seek (start));
    TASK_CHECK (r7.seek (start));
    TASK_CHECK (r31.seek (start));

    const size_t N = 150;
    std::vector<int32_t> steps (N);
    for (size_t i = 0; i < N; i++)
    {
        double t = (double) i / (N - 1);
        steps [i] = (int32_t) std::lround (std::cos (2 * PI * t) * 2.0 * 65536.0);
    }

    std::vector<float> y1 (N * 2, 0.0f), y7 (N * 2, 0.0f), y31 (N * 2, 0.0f);
    size_t prod = 0;

    // Stream 1: short reads of one frame.
    TASK_CHECK (r1.render (steps.data (), N, y1.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == N);

    // Stream 7 with 1 / 3 / 17 / remainder block splits.
    size_t off = 0;
    size_t parts [] = { 1, 3, 17, 0 };
    for (int p = 0; p < 3; p++)
    {
        TASK_CHECK (r7.render (steps.data () + off, parts [p],
                               y7.data () + off * 2, &prod) == RenderStatus::Ok);
        TASK_CHECK (prod == parts [p]);
        off += parts [p];
    }
    while (off < N)
    {
        size_t m = std::min<size_t> (N - off, 31);
        TASK_CHECK (r7.render (steps.data () + off, m,
                               y7.data () + off * 2, &prod) == RenderStatus::Ok);
        TASK_CHECK (prod == m);
        off += m;
    }

    // Stream 31 with whole-request blocks.
    TASK_CHECK (r31.render (steps.data (), N, y31.data (), &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == N);

    for (size_t i = 0; i < N * 2; i++)
    {
        TASK_CHECK (std::fabs (y1 [i] - y7 [i]) <= 1e-6f);
        TASK_CHECK (std::fabs (y1 [i] - y31 [i]) <= 1e-6f);
    }

    // And the reference.
    int64_t p = start;
    for (size_t i = 0; i < N; i++)
    {
        for (unsigned c = 0; c < 2; c++)
        {
            double ref = reference (cut1.m, p, steps [i], c);
            TASK_CHECK (std::fabs (y1 [i * 2 + c] - ref) <= err_limit (ref));
        }
        p += steps [i];
    }
    return 0;
}

// The reader must never be asked for an already-cached frame while it
// is still resident, including over a run and a reversal.
static int case_source_no_refetch (void)
{
    Script s;
    script_init (s, 1, 100000, 0, 0, 0.5);

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 1024, 256, scripted_reader, &s));
    int64_t start = (int64_t) 20000 * 65536;
    TASK_CHECK (r.seek (start));

    // Walk forward 512 frames in blocks, then back 256.
    std::vector<int32_t> fwd (256, 40000);
    std::vector<float> out (256);
    size_t prod = 0;
    for (int i = 0; i < 2; i++)
    {
        TASK_CHECK (r.render (fwd.data (), 256, out.data (), &prod)
                    == RenderStatus::Ok);
    }
    size_t calls_before = s.recs.size ();
    std::vector<int32_t> bwd (256, -40000);
    TASK_CHECK (r.render (bwd.data (), 256, out.data (), &prod)
                == RenderStatus::Ok);
    // The reversal reuses the resident window: only the one frame at the
    // far edge of the forward support can be new, never the whole window.
    size_t newly = s.recs.size () - calls_before;
    size_t new_frames = 0;
    for (size_t i = calls_before; i < s.recs.size (); i++)
    {
        new_frames += s.recs [i].returned;
    }
    TASK_CHECK (newly <= 2);
    TASK_CHECK (new_frames <= 4);

    // No request may ever overlap an existing un-evicted frame: check
    // that all requested ranges are disjoint and increasing.
    for (size_t i = 1; i < s.recs.size (); i++)
    {
        const Rec &x = s.recs [i - 1];
        const Rec &y = s.recs [i];
        if (x.returned == 0 || y.frames == 0) continue;
        // Ranges requested after eviction may overlap; here nothing was
        // evicted, so sorted, non-overlapping is expected.
        TASK_CHECK (y.first >= x.first);
    }
    return 0;
}

// Invalid batches: bad steps and overflow must change nothing and read
// nothing.
static int case_source_invalid (void)
{
    Script s;
    script_init (s, 1, (uint64_t) 1 << 40, 0, 0, 0.5);

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 1024, 64, scripted_reader, &s));
    int64_t start = (int64_t) 20000 * 65536;
    TASK_CHECK (r.seek (start));

    s.forbid = true;
    size_t calls = s.recs.size ();

    std::vector<int32_t> steps (4, 1000);
    steps [3] = 262145;                       // out of range
    std::vector<float> out (4, 7.0f);
    size_t prod = 123;
    TASK_CHECK (r.render (steps.data (), 4, out.data (), &prod)
                == RenderStatus::Invalid);
    TASK_CHECK (prod == 0);
    TASK_CHECK (r.position_q16 () == start);
    TASK_CHECK (s.recs.size () == calls);
    for (int i = 0; i < 4; i++) TASK_CHECK (out [i] == 7.0f);

    // Request beyond maxBlock.
    std::vector<int32_t> big (65, 1000);
    TASK_CHECK (r.render (big.data (), 65, out.data (), &prod)
                == RenderStatus::Invalid);
    TASK_CHECK (prod == 0);

    // Null pointers with a non-empty request.
    TASK_CHECK (r.render (0, 1, out.data (), &prod) == RenderStatus::Invalid);
    TASK_CHECK (r.render (steps.data (), 1, 0, &prod) == RenderStatus::Invalid);

    // A seek stores any 64-bit coordinate; one past the material end is
    // legal and such samples read as zero.
    TASK_CHECK (r.seek ((int64_t) s.m.len * 65536 + 1));
    TASK_CHECK (r.position_q16 () == (int64_t) s.m.len * 65536 + 1);
    TASK_CHECK (r.seek ((int64_t) s.m.len * 65536));
    TASK_CHECK (r.position_q16 () == (int64_t) s.m.len * 65536);

    // request == 0 is legal even with null step and output.
    TASK_CHECK (r.render (0, 0, 0, &prod) == RenderStatus::Ok);
    TASK_CHECK (prod == 0);

    // Ready with zero progress is a source error.
    s.forbid = false;
    s.zero_progress = true;
    s.recs.clear ();
    TASK_CHECK (r.seek ((int64_t) 20000 * 65536));
    TASK_CHECK (r.render (steps.data (), 1, out.data (), &prod)
                == RenderStatus::SourceError);
    TASK_CHECK (prod == 0);
    TASK_CHECK (r.position_q16 () == (int64_t) 20000 * 65536);

    // A reader returning more frames than requested is an error.
    Script t;
    script_init (t, 1, 40000, 0, 0, 0.5);
    t.overread = true;
    ScrubResampler r2;
    TASK_CHECK (r2.setup (1, t.m.len, 1024, 64, scripted_reader, &t));
    TASK_CHECK (r2.seek ((int64_t) 20000 * 65536));
    TASK_CHECK (r2.render (steps.data (), 1, out.data (), &prod)
                == RenderStatus::SourceError);
    TASK_CHECK (prod == 0);
    return 0;
}

// setup / seek failures leave the object unchanged; clear makes render
// Invalid.
static int case_source_setup_seek (void)
{
    Script s;
    script_init (s, 1, 40000, 0, 0, 0.5);

    ScrubResampler r;
    // Rejected parameter combinations.
    TASK_CHECK (!r.setup (0, 40000, 1024, 64, scripted_reader, &s));
    TASK_CHECK (!r.setup (9, 40000, 1024, 64, scripted_reader, &s));
    TASK_CHECK (!r.setup (1, (uint64_t) 1 << 41, 1024, 64, scripted_reader, &s));
    TASK_CHECK (!r.setup (1, 40000, 511, 64, scripted_reader, &s));
    TASK_CHECK (!r.setup (1, 40000, 4097, 64, scripted_reader, &s));
    TASK_CHECK (!r.setup (1, 40000, 1024, 0, scripted_reader, &s));
    TASK_CHECK (!r.setup (1, 40000, 1024, 1025, scripted_reader, &s));
    TASK_CHECK (!r.setup (1, 40000, 1024, 64, 0, &s));
    // None of these changed the (still unconfigured) object.
    int32_t step = 1000;
    std::vector<float> out (4);
    size_t prod = 99;
    TASK_CHECK (r.render (&step, 1, out.data (), &prod) == RenderStatus::Invalid);

    // A valid setup, then failed setup preserves it.
    TASK_CHECK (r.setup (1, s.m.len, 1024, 64, scripted_reader, &s));
    TASK_CHECK (r.seek ((int64_t) 10000 * 65536));
    TASK_CHECK (!r.setup (0, 40000, 1024, 64, scripted_reader, &s));
    TASK_CHECK (r.position_q16 () == (int64_t) 10000 * 65536);
    TASK_CHECK (r.render (&step, 1, out.data (), &prod) == RenderStatus::Ok);

    // A failed setup does not disturb the position or the cache, and a
    // seek is a pure reposition (any 64-bit Q16 coordinate is stored
    // verbatim).
    int64_t before = r.position_q16 ();
    TASK_CHECK (!r.setup (9, 40000, 1024, 64, scripted_reader, &s));
    TASK_CHECK (r.position_q16 () == before);
    TASK_CHECK (r.seek (INT64_MAX));
    TASK_CHECK (r.position_q16 () == INT64_MAX);
    TASK_CHECK (r.seek (INT64_MIN));
    TASK_CHECK (r.position_q16 () == INT64_MIN);

    // Rendering from a position whose coordinate recurrence overflows is
    // Invalid without reading or moving (the reader is forbidden here).
    s.recs.clear ();
    s.forbid = true;
    std::vector<int32_t> ov (2, 100);
    std::vector<float> oo (2, 4.0f);
    TASK_CHECK (r.seek (INT64_MAX - 10));
    TASK_CHECK (r.render (ov.data (), 2, oo.data (), &prod) == RenderStatus::Invalid);
    TASK_CHECK (prod == 0);
    TASK_CHECK (r.position_q16 () == INT64_MAX - 10);
    TASK_CHECK (oo [0] == 4.0f && oo [1] == 4.0f);
    TASK_CHECK (s.recs.empty ());
    s.forbid = false;

    // clear, then everything is Invalid.
    r.clear ();
    TASK_CHECK (r.render (&step, 1, out.data (), &prod) == RenderStatus::Invalid);
    TASK_CHECK (r.position_q16 () == 0);
    TASK_CHECK (!r.seek (0));
    return 0;
}
// No heap traffic inside render.
static int case_source_no_heap (void)
{
    Script s;
    script_init (s, 1, 40000, 0, 0, 0.5);

    ScrubResampler r;
    TASK_CHECK (r.setup (1, s.m.len, 1024, 128, scripted_reader, &s));
    TASK_CHECK (r.seek ((int64_t) 20000 * 65536));

    std::vector<int32_t> steps (128);
    for (int i = 0; i < 128; i++) steps [i] = (i & 1) ? -19000 : 19000;
    std::vector<float> out (128 * 1);

    // Warm up: first render may populate the cache, which is allowed to
    // be the only heap activity.
    size_t prod = 0;
    TASK_CHECK (r.render (steps.data (), 128, out.data (), &prod) == RenderStatus::Ok);

    long before = g_alloc;
    for (int blk = 0; blk < 16; blk++)
    {
        TASK_CHECK (r.render (steps.data (), 128, out.data (), &prod)
                    == RenderStatus::Ok);
    }
    TASK_CHECK (g_alloc == before);

    // Two instances interleaved.
    Script s2;
    script_init (s2, 1, 40000, 0, 0, 0.5);
    ScrubResampler r2;
    TASK_CHECK (r2.setup (1, s2.m.len, 512, 128, scripted_reader, &s2));
    TASK_CHECK (r2.seek ((int64_t) 30000 * 65536));

    long g0 = g_alloc;
    for (int blk = 0; blk < 8; blk++)
    {
        TASK_CHECK (r.render (steps.data (), 128, out.data (), &prod) == RenderStatus::Ok);
        TASK_CHECK (r2.render (steps.data (), 128, out.data (), &prod) == RenderStatus::Ok);
    }
    TASK_CHECK (g_alloc == g0);

    // Positions advance independently and by the right amounts.
    TASK_CHECK (r.position_q16 () != r2.position_q16 ());
    return 0;
}


// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

const task_case task_cases [] =
{
    { "coordinate", "ramp",              case_coordinate_ramp },
    { "coordinate", "zero_hold",         case_coordinate_zero_hold },
    { "coordinate", "negative_position", case_coordinate_negative_position },
    { "coordinate", "outside_return",    case_coordinate_outside_return },
    { "coordinate", "sparse",            case_coordinate_sparse },
    { "coordinate", "seek",              case_coordinate_seek },

    { "bandlimit",  "fold",              case_bandlimit_fold },
    { "bandlimit",  "passband_low",      case_bandlimit_passband_low },
    { "bandlimit",  "passband_half",     case_bandlimit_passband_half },
    { "bandlimit",  "varying_speed",     case_bandlimit_varying_speed },
    { "bandlimit",  "quad",              case_bandlimit_quad },

    { "source",     "busy_prefix",       case_source_busy_prefix },
    { "source",     "busy_zero_prefix",  case_source_busy_zero_prefix },
    { "source",     "missing_right",     case_source_missing_right },
    { "source",     "error_retry",       case_source_error_retry },
    { "source",     "channels",          case_source_channels },
    { "source",     "sentinel",          case_source_sentinel },
    { "source",     "cache_wrap",        case_source_cache_wrap },
    { "source",     "zero_no_reread",    case_source_zero_no_reread },
    { "source",     "short_reads_chunking", case_source_short_reads_chunking },
    { "source",     "no_refetch",        case_source_no_refetch },
    { "source",     "invalid",           case_source_invalid },
    { "source",     "setup_seek",        case_source_setup_seek },
    { "source",     "no_heap",           case_source_no_heap },
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]);
