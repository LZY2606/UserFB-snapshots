#include "PhysicalModeling/resonator.h"
#include "check.h"
#include <cmath>
#include <cstddef>

using daisysp::Resonator;

namespace
{
// ---------------------------------------------------------------------------
// Independent scalar reference. The SVF recursion, the fasttan approximation
// constants and the mode frequency/Q schedule are copied from the production
// math so the spatial entry can be checked sample by sample.
// ---------------------------------------------------------------------------
constexpr float kRefPi = 3.1415927410125732421875f;

float RefFastTan(float f)
{
    const float pi_pow3 = kRefPi * kRefPi * kRefPi;
    const float pi_pow5 = pi_pow3 * kRefPi * kRefPi;
    const float a       = 3.260e-01f * pi_pow3;
    const float b       = 1.823e-01f * pi_pow5;
    const float f2      = f * f;
    return f * (kRefPi + f2 * (a + b * f2));
}

float RefCalcStiff(float sig)
{
    if(sig < .25f)
    {
        sig = .25f - sig;
        sig = -sig * .25f;
    }
    else if(sig < .3f)
    {
        sig = 0.f;
    }
    else if(sig < .9f)
    {
        sig -= .3f;
        sig *= 1.f / .6f;
    }
    else
    {
        sig -= .9f;
        sig *= 10.f;
        sig *= sig;
        sig = 1.5f - std::cos(sig * kRefPi) * .5f;
    }
    return sig;
}

float RefNthHarmonicCompensation(int n, float stiffness)
{
    float stretch_factor = 1.0f;
    for(int i = 0; i < n - 1; ++i)
    {
        stretch_factor += stiffness;
        if(stiffness < 0.0f)
        {
            stiffness *= 0.93f;
        }
        else
        {
            stiffness *= 0.98f;
        }
    }
    return 1.0f / stretch_factor;
}

struct RefMode
{
    float s1 = 0.0f;
    float s2 = 0.0f;

    float Step(float f, float q, float in)
    {
        const float g   = RefFastTan(f);
        const float r   = 1.0f / q;
        const float h   = 1.0f / (1.0f + r * g + g * g);
        const float rpg = r + g;
        const float hp  = (in - rpg * s1 - s2) * h;
        const float bp  = g * hp + s1;
        s1              = g * hp + bp;
        const float lp  = g * bp + s2;
        s2              = g * bp + lp;
        return bp;
    }
};

class RefResonator
{
  public:
    void Init(int resolution,
              float sample_rate,
              float freq_hz,
              float structure,
              float brightness,
              float damping)
    {
        resolution_ = resolution;
        frequency_  = freq_hz / sample_rate;
        structure_  = structure;
        brightness_ = brightness;
        damping_    = damping;
        ComputeParams();
    }

    // Legacy path: only complete groups of four are mixed, with the Init
    // position gain. The incomplete final batch is not advanced.
    float LegacyStep(float in, float init_position)
    {
        const float amp = std::cos(init_position * 2.0f * kRefPi) * 0.25f;
        float       out = 0.0f;
        const int  full_batches = resolution_ / 4;
        for(int batch = 0; batch < full_batches; ++batch)
        {
            for(int lane = 0; lane < 4; ++lane)
            {
                const int   i  = batch * 4 + lane;
                const float bp = modes_[i].Step(f_[i], q_[i], in);
                out += amp * (1.0f - f_[i] * 2.0f) * bp;
            }
        }
        return out;
    }

    // Spatial path: every active mode advances, strike weight on the input,
    // pickup weights on the band-pass outputs.
    void SpatialStep(float exc,
                     float strike_pos,
                     float pl_pos,
                     float pr_pos,
                     float* out_l,
                     float* out_r)
    {
        float left = 0.0f, right = 0.0f;
        for(int i = 0; i < resolution_; ++i)
        {
            const int   k      = i + 1; // 1-based mode number
            const float strike = std::sin(static_cast<float>(k) * kRefPi
                                          * strike_pos);
            const float bp     = modes_[i].Step(f_[i], q_[i], exc * strike);
            left += bp * std::sin(static_cast<float>(k) * kRefPi * pl_pos);
            right += bp * std::sin(static_cast<float>(k) * kRefPi * pr_pos);
        }
        *out_l = left;
        *out_r = right;
    }

    // Test hook: band-pass output of a mode without consuming a step.
    bool ModeWasExcited(int i) const { return modes_[i].s1 != 0.0f; }

    // Test hook: stored state magnitude, used to inspect node strikes.
    float ModeStateMagnitude(int i) const
    {
        return std::fabs(modes_[i].s1) + std::fabs(modes_[i].s2);
    }

  private:
    void ComputeParams()
    {
        float stiffness  = RefCalcStiff(structure_);
        const float f0   = frequency_
                         * RefNthHarmonicCompensation(3, stiffness);
        float brightness = brightness_;

        float harmonic       = f0;
        float stretch_factor = 1.0f;

        const float q_sqrt = std::pow(
            2.0f, (damping_ * 79.7f) * (1.f / 12.f));
        float q = 500.0f * q_sqrt * q_sqrt;
        brightness *= 1.0f - structure_ * 0.3f;
        brightness *= 1.0f - damping_ * 0.3f;
        const float q_loss
            = brightness * (2.0f - brightness) * 0.85f + 0.15f;

        for(int i = 0; i < resolution_; ++i)
        {
            float mode_frequency = harmonic * stretch_factor;
            if(mode_frequency >= 0.499f)
            {
                mode_frequency = 0.499f;
            }
            f_[i] = mode_frequency;
            q_[i] = 1.0f + mode_frequency * q;

            stretch_factor += stiffness;
            if(stiffness < 0.0f)
            {
                stiffness *= 0.93f;
            }
            else
            {
                stiffness *= 0.98f;
            }
            harmonic += f0;
            q *= q_loss;
        }
    }

    int     resolution_ = 0;
    float   frequency_ = 0.0f, structure_ = 0.0f, brightness_ = 0.0f,
          damping_ = 0.0f;
    float   f_[24] = {};
    float   q_[24] = {};
    RefMode modes_[24];
};

bool Close(float a, float b)
{
    return std::fabs(a - b) <= 1e-6f + 1e-5f * std::fabs(b);
}

// High-Q modes (damping 0 -> Q up to 500) amplify sub-ULP differences in
// the independently reimplemented frequency/Q schedule over hundreds of
// samples. The recursion itself is checked bit-exactly elsewhere; here a
// relative tolerance is the physically meaningful comparison.
bool CloseLoose(float a, float b)
{
    return std::fabs(a - b) <= 3e-5f + 3e-3f * std::fabs(b);
}

void DefaultSettings(Resonator& r, float freq = 220.0f)
{
    r.SetFreq(freq);
    r.SetStructure(0.5f);
    r.SetBrightness(0.5f);
    r.SetDamping(0.5f);
}

void DefaultSettings(RefResonator& r, float freq = 220.0f)
{
    r.Init(8, 48000.0f, freq, 0.5f, 0.5f, 0.5f);
}

constexpr int kFrames = 300;

// ---------------------------------------------------------------------------
// excitation group
// ---------------------------------------------------------------------------
int ExcitationMatchesReference()
{
    Resonator r;
    r.Init(0.25f, 8, 48000.0f);
    DefaultSettings(r);
    RefResonator ref;
    DefaultSettings(ref);

    double ring_energy = 0.0;
    for(int t = 0; t < kFrames; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f; // impulse then all zeros
        float       l = 0.0f, rr = 0.0f;
        r.ProcessSpatial(exc, 0.37f, 0.2f, 0.8f, &l, &rr);

        float rl = 0.0f, rrr = 0.0f;
        ref.SpatialStep(exc, 0.37f, 0.2f, 0.8f, &rl, &rrr);

        TASK_CHECK(std::isfinite(l) && std::isfinite(rr));
        TASK_CHECK(Close(l, rl));
        TASK_CHECK(Close(rr, rrr));
        if(t >= 64)
        {
            ring_energy += static_cast<double>(l) * l
                         + static_cast<double>(rr) * rr;
        }
    }
    // The single strike keeps ringing long after the excitation stopped.
    TASK_CHECK(ring_energy > 1e-8);
    return 0;
}

int NodeStrikeSilencesModes()
{
    // Strike at either boundary: sin(k*pi*0) is exactly zero and
    // sin(k*pi*1) rounds to ~1e-7 with the float PI constant, so both
    // channels must stay silent up to that residual.
    for(float node : {0.0f, 1.0f})
    {
        Resonator r;
        r.Init(0.25f, 8, 48000.0f);
        DefaultSettings(r);
        for(int t = 0; t < 64; ++t)
        {
            const float exc = (t == 0) ? 1.0f : 0.0f;
            float       l = 0.0f, rr = 0.0f;
            r.ProcessSpatial(exc, node, 0.3f, 0.7f, &l, &rr);
            TASK_CHECK(std::fabs(l) < 1e-6f && std::fabs(rr) < 1e-6f);
        }
    }

    // Strike at p = 0.5: even-numbered modes sit on a node. The reference
    // shows their states stay at the float residual while odd modes ring,
    // and production must match the reference sample by sample.
    Resonator r;
    r.Init(0.25f, 8, 48000.0f);
    DefaultSettings(r);
    RefResonator ref;
    DefaultSettings(ref);

    bool odd_audible = false;
    for(int t = 0; t < kFrames; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        float       l = 0.0f, rr = 0.0f;
        r.ProcessSpatial(exc, 0.5f, 0.3f, 0.7f, &l, &rr);
        float rl = 0.0f, rrr = 0.0f;
        ref.SpatialStep(exc, 0.5f, 0.3f, 0.7f, &rl, &rrr);
        TASK_CHECK(Close(l, rl));
        TASK_CHECK(Close(rr, rrr));
        odd_audible = odd_audible || std::fabs(l) > 1e-6f;
    }
    for(int i = 0; i < 8; ++i)
    {
        if((i + 1) % 2 == 0)
        {
            // Nodal modes only ever see the sinf(PI_F) residual input.
            TASK_CHECK(ref.ModeStateMagnitude(i) < 1e-5f);
        }
        else
        {
            TASK_CHECK(ref.ModeWasExcited(i));
        }
    }
    TASK_CHECK(odd_audible);
    return 0;
}

int RingingDecaysAfterSingleImpulse()
{
    Resonator r;
    r.Init(0.25f, 4, 48000.0f);
    r.SetFreq(8000.0f);
    r.SetStructure(0.5f);
    r.SetBrightness(0.5f);
    r.SetDamping(0.0f);
    RefResonator ref;
    ref.Init(4, 48000.0f, 8000.0f, 0.5f, 0.5f, 0.0f);

    double early = 0.0, late = 0.0;
    for(int t = 0; t < 600; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        float       l = 0.0f, rr = 0.0f;
        r.ProcessSpatial(exc, 0.4f, 0.25f, 0.75f, &l, &rr);
        float rl = 0.0f, rrr = 0.0f;
        ref.SpatialStep(exc, 0.4f, 0.25f, 0.75f, &rl, &rrr);
        TASK_CHECK(std::isfinite(l) && std::isfinite(rr));
        TASK_CHECK(CloseLoose(l, rl));
        TASK_CHECK(CloseLoose(rr, rrr));
        const double e = static_cast<double>(l) * l
                       + static_cast<double>(rr) * rr;
        if(t >= 1 && t < 150)
        {
            early += e;
        }
        if(t >= 450)
        {
            late += e;
        }
    }
    TASK_CHECK(early > 0.0);
    TASK_CHECK(late < early * 0.9);
    return 0;
}

// The SVF recursion used by the spatial entry must match the documented
// state equations bit-for-bit. This pins down the part the whole-modal
// reference cannot once sub-ULP frequency/Q differences accumulate.
int SpatialSvfRecursionIsBitExact()
{
    constexpr int   kLanes = 4;
    const float f[kLanes] = {0.02f, 0.071f, 0.13f, 0.21f};
    const float q[kLanes] = {3.0f, 17.0f, 80.0f, 240.0f};

    daisysp::ResonatorSvf<kLanes> svf;
    svf.Init();
    RefMode scalar[kLanes];

    for(int t = 0; t < 400; ++t)
    {
        const float in_base = (t == 0) ? 1.0f : 0.0f;
        float       in[kLanes], bp[kLanes];
        for(int i = 0; i < kLanes; ++i)
        {
            // Per-lane inputs, as the spatial entry feeds them.
            in[i] = in_base * std::sin(static_cast<float>(i + 1) * kRefPi
                                       * 0.37f);
        }
        svf.ProcessBandpass(f, q, in, bp, kLanes);
        for(int i = 0; i < kLanes; ++i)
        {
            const float expect = scalar[i].Step(f[i], q[i], in[i]);
            TASK_CHECK(bp[i] == expect);
        }
    }
    return 0;
}

// An incomplete final batch must advance only the existing lanes; the
// empty lanes' states stay at their Init values and emit nothing.
int PartialBatchLeavesEmptyLanesUntouched()
{
    constexpr int kLanes = 4;
    const float f[kLanes] = {0.03f, 0.09f, 0.15f, 0.25f};
    const float q[kLanes] = {5.0f, 20.0f, 60.0f, 150.0f};
    const float in[kLanes] = {1.0f, 1.0f, 0.0f, 0.0f};
    float       bp[kLanes] = {-1.0f, -1.0f, -1.0f, -1.0f};

    daisysp::ResonatorSvf<kLanes> svf;
    svf.Init();
    svf.ProcessBandpass(f, q, in, bp, 2); // only the first two lanes exist

    // The two active lanes produced band-pass outputs...
    TASK_CHECK(bp[0] != 0.0f);
    TASK_CHECK(std::isfinite(bp[1]));
    // ...while the empty lanes were never written and never advance.
    TASK_CHECK(bp[2] == -1.0f && bp[3] == -1.0f);

    // A full batch afterwards still runs all four lanes from their own
    // states: lanes 2 and 3 start ringing from zero exactly as freshly
    // initialized filters would.
    daisysp::ResonatorSvf<kLanes> fresh;
    fresh.Init();
    const float all_in[kLanes] = {0.5f, 0.5f, 0.5f, 0.5f};
    float       bp_a[kLanes], bp_f[kLanes];
    svf.ProcessBandpass(f, q, all_in, bp_a, kLanes);
    fresh.ProcessBandpass(f, q, all_in, bp_f, kLanes);
    TASK_CHECK(bp_a[2] == bp_f[2]);
    TASK_CHECK(bp_a[3] == bp_f[3]);
    return 0;
}

// ---------------------------------------------------------------------------
// pickup group
// ---------------------------------------------------------------------------
int MovingPickupMatchesReference()
{
    Resonator r;
    r.Init(0.25f, 8, 48000.0f);
    DefaultSettings(r);
    RefResonator ref;
    DefaultSettings(ref);

    for(int t = 0; t < kFrames; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        // Both pickups move while the body is still ringing.
        const float pl = 0.5f + 0.4f * std::sin(t * 0.05f);
        const float pr = 1.0f - pl;
        float       l = 0.0f, rr = 0.0f;
        r.ProcessSpatial(exc, 0.4f, pl, pr, &l, &rr);
        float rl = 0.0f, rrr = 0.0f;
        ref.SpatialStep(exc, 0.4f, pl, pr, &rl, &rrr);
        TASK_CHECK(Close(l, rl));
        TASK_CHECK(Close(rr, rrr));
    }
    return 0;
}

int MovementDoesNotTouchModeHistory()
{
    // Two identical bodies receive the same strike. One keeps fixed pickups;
    // the other wanders and returns to the fixed pickup positions on
    // selected samples. Those samples must be identical because moving a
    // pickup only changes output weights, never the mode states.
    Resonator fixed, moving;
    fixed.Init(0.1f, 8, 48000.0f);
    moving.Init(0.1f, 8, 48000.0f);
    DefaultSettings(fixed);
    DefaultSettings(moving);

    const int check_samples[] = {5, 33, 91, 200};
    for(int t = 0; t < kFrames; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        float       fl = 0.0f, fr = 0.0f, ml = 0.0f, mr = 0.0f;
        fixed.ProcessSpatial(exc, 0.4f, 0.3f, 0.7f, &fl, &fr);

        bool at_check_sample = false;
        for(int sample : check_samples)
        {
            at_check_sample = at_check_sample || sample == t;
        }

        if(at_check_sample)
        {
            // Same pickup positions as the fixed body: identical state must
            // produce identical outputs.
            moving.ProcessSpatial(exc, 0.4f, 0.3f, 0.7f, &ml, &mr);
            TASK_CHECK(Close(ml, fl));
            TASK_CHECK(Close(mr, fr));
        }
        else
        {
            const float wander = 0.4f + 0.35f * std::cos(t * 0.11f);
            moving.ProcessSpatial(exc, 0.4f, 1.0f - wander, wander, &ml, &mr);
        }
    }
    return 0;
}

int ChannelsSwapWithPickupArguments()
{
    Resonator a, b;
    a.Init(0.2f, 8, 48000.0f);
    b.Init(0.2f, 8, 48000.0f);
    DefaultSettings(a);
    DefaultSettings(b);

    for(int t = 0; t < kFrames; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        const float pl  = 0.17f + 0.1f * std::sin(t * 0.07f);
        const float pr  = 0.83f - 0.1f * std::sin(t * 0.07f);
        float       al = 0.0f, ar = 0.0f, bl = 0.0f, br = 0.0f;
        a.ProcessSpatial(exc, 0.45f, pl, pr, &al, &ar);
        b.ProcessSpatial(exc, 0.45f, pr, pl, &bl, &br);
        TASK_CHECK(Close(al, br));
        TASK_CHECK(Close(ar, bl));
    }
    return 0;
}

int CoincidentPickupsGiveIdenticalChannels()
{
    Resonator r;
    r.Init(0.25f, 8, 48000.0f);
    DefaultSettings(r);

    for(int t = 0; t < kFrames; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        const float p   = 0.2f + 0.6f * (static_cast<float>(t) / kFrames);
        float       l = 0.0f, rr = 0.0f;
        r.ProcessSpatial(exc, 0.4f, p, p, &l, &rr);
        TASK_CHECK(l == rr);
    }
    return 0;
}

int PickupNodeThenMoveKeepsRinging()
{
    // Pickups at p = 0 are on every mode's node: output must be exactly
    // zero while the modes keep ringing internally. Moving away must reveal
    // the preserved ringing immediately.
    Resonator r;
    r.Init(0.25f, 8, 48000.0f);
    DefaultSettings(r);
    RefResonator ref;
    DefaultSettings(ref);

    bool heard_after_move = false;
    for(int t = 0; t < kFrames; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        const float p   = (t < 50) ? 0.0f : 0.5f;
        float       l = 0.0f, rr = 0.0f;
        r.ProcessSpatial(exc, 0.4f, p, p, &l, &rr);
        float rl = 0.0f, rrr = 0.0f;
        ref.SpatialStep(exc, 0.4f, p, p, &rl, &rrr);
        TASK_CHECK(Close(l, rl));
        TASK_CHECK(Close(rr, rrr));
        if(t < 50)
        {
            TASK_CHECK(l == 0.0f && rr == 0.0f);
        }
        else if(std::fabs(l) > 1e-7f)
        {
            heard_after_move = true;
        }
    }
    TASK_CHECK(heard_after_move);
    return 0;
}

// ---------------------------------------------------------------------------
// compatibility group
// ---------------------------------------------------------------------------
int LegacyProcessMatchesReference()
{
    constexpr int    kRes = 6; // incomplete final batch (two active lanes)
    constexpr float  kPos = 0.08f;
    Resonator r;
    r.Init(kPos, kRes, 48000.0f);
    r.SetFreq(170.0f);
    r.SetStructure(0.5f);
    r.SetBrightness(0.5f);
    r.SetDamping(0.5f);
    RefResonator ref;
    ref.Init(kRes, 48000.0f, 170.0f, 0.5f, 0.5f, 0.5f);

    double energy = 0.0;
    for(int t = 0; t < 256; ++t)
    {
        const float in = (t == 0) ? 1.0f : 0.0f;
        const float x  = r.Process(in);
        const float rx = ref.LegacyStep(in, kPos);
        TASK_CHECK(std::isfinite(x));
        TASK_CHECK(Close(x, rx));
        energy += static_cast<double>(x) * x;
    }
    TASK_CHECK(energy > 1e-6);
    return 0;
}

int PartialBatchInaudibleToLegacyAudibleToSpatial()
{
    Resonator six, four;
    six.Init(0.13f, 6, 48000.0f);
    four.Init(0.13f, 4, 48000.0f);
    DefaultSettings(six, 300.0f);
    DefaultSettings(four, 300.0f);

    double legacy_diff = 0.0;
    double spatial_diff = 0.0;
    for(int t = 0; t < 200; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        // Legacy entry: the partial batch never sounds, so 6 and 4 match.
        legacy_diff += std::fabs(six.Process(exc) - four.Process(exc));

        float sl = 0.0f, sr = 0.0f, fl = 0.0f, fr = 0.0f;
        six.ProcessSpatial(exc, 0.4f, 0.3f, 0.7f, &sl, &sr);
        four.ProcessSpatial(exc, 0.4f, 0.3f, 0.7f, &fl, &fr);
        spatial_diff += std::fabs(sl - fl) + std::fabs(sr - fr);
    }
    TASK_CHECK(legacy_diff <= 1e-20);
    TASK_CHECK(spatial_diff > 1e-6);
    return 0;
}

int InterleavedCallsEachAdvanceOneTick()
{
    constexpr int   kRes = 6;
    constexpr float kPos = 0.13f;
    Resonator r;
    r.Init(kPos, kRes, 48000.0f);
    DefaultSettings(r, 240.0f);
    RefResonator ref;
    ref.Init(kRes, 48000.0f, 240.0f, 0.5f, 0.5f, 0.5f);

    for(int t = 0; t < 200; ++t)
    {
        // Legacy and spatial calls share one frame loop on the same object.
        const float legacy_in = (t == 0) ? 1.0f : 0.0f;
        const float x         = r.Process(legacy_in);
        const float rx        = ref.LegacyStep(legacy_in, kPos);
        TASK_CHECK(Close(x, rx));

        const float spatial_exc = (t == 10) ? 1.0f : 0.0f;
        const float pl = 0.5f + 0.3f * std::sin(t * 0.09f);
        const float pr = 1.0f - pl;
        float       l = 0.0f, rr = 0.0f;
        r.ProcessSpatial(spatial_exc, 0.45f, pl, pr, &l, &rr);
        float rl = 0.0f, rrr = 0.0f;
        ref.SpatialStep(spatial_exc, 0.45f, pl, pr, &rl, &rrr);
        TASK_CHECK(Close(l, rl));
        TASK_CHECK(Close(rr, rrr));
    }
    return 0;
}

int SpatialIgnoresInitPosition()
{
    Resonator a, b;
    a.Init(0.08f, 8, 48000.0f);
    b.Init(0.27f, 8, 48000.0f);
    DefaultSettings(a);
    DefaultSettings(b);

    double legacy_distinction = 0.0;
    for(int t = 0; t < 256; ++t)
    {
        const float exc = (t == 0) ? 1.0f : 0.0f;
        // Spatial outputs must not carry the legacy Init position gain.
        float al = 0.0f, ar = 0.0f, bl = 0.0f, br = 0.0f;
        a.ProcessSpatial(exc, 0.4f, 0.3f, 0.7f, &al, &ar);
        b.ProcessSpatial(exc, 0.4f, 0.3f, 0.7f, &bl, &br);
        TASK_CHECK(al == bl);
        TASK_CHECK(ar == br);

        legacy_distinction += std::fabs(a.Process(exc) - b.Process(exc));
    }
    // The old entry still distinguishes the two Init positions.
    TASK_CHECK(legacy_distinction > 1e-4);
    return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Registration (groups required by task_support/README.md). Must have
// external linkage: the bundled C driver references these symbols.
// ---------------------------------------------------------------------------
const task_case task_cases[] = {
    {"excitation", "impulse_then_zeros_matches_reference",
     ExcitationMatchesReference},
    {"excitation", "node_strike_silences_modes", NodeStrikeSilencesModes},
    {"excitation", "ringing_decays_after_single_impulse",
     RingingDecaysAfterSingleImpulse},
    {"excitation", "svf_recursion_is_bit_exact",
     SpatialSvfRecursionIsBitExact},
    {"excitation", "partial_batch_leaves_empty_lanes_untouched",
     PartialBatchLeavesEmptyLanesUntouched},

    {"pickup", "moving_pickup_matches_reference",
     MovingPickupMatchesReference},
    {"pickup", "movement_keeps_mode_history", MovementDoesNotTouchModeHistory},
    {"pickup", "channel_swap_with_pickup_arguments", ChannelsSwapWithPickupArguments},
    {"pickup", "coincident_pickups_give_identical_channels",
     CoincidentPickupsGiveIdenticalChannels},
    {"pickup", "pickup_node_then_move_keeps_ringing",
     PickupNodeThenMoveKeepsRinging},

    {"compatibility", "legacy_process_matches_reference",
     LegacyProcessMatchesReference},
    {"compatibility", "partial_batch_legacy_inaudible_spatial_audible",
     PartialBatchInaudibleToLegacyAudibleToSpatial},
    {"compatibility", "interleaved_calls_advance_one_tick_each",
     InterleavedCallsEachAdvanceOneTick},
    {"compatibility", "spatial_ignores_init_position",
     SpatialIgnoresInitPosition},
};
const size_t task_case_count
    = sizeof(task_cases) / sizeof(task_cases[0]);
