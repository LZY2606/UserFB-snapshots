// Regression tests for between-block SOS state migration.
//
// Registered with the shipped driver through task_cases /
// task_case_count.  Every case returns 0 on success and uses
// TASK_CHECK for production-result assertions; a failed assertion
// returns the case immediately.

#include "Iir.h"
#include "task_support/check.h"

#include <array>
#include <cmath>
#include <cstddef>

namespace {

constexpr double kPi = 3.14159265358979323846;

template <std::size_t N>
using TdfChain = Iir::Custom::SOSCascade<N, Iir::TransposedDirectFormII>;

// Always-positive, always-nonzero "audio" signal made of three tones.
double soundSample (long n, double seed)
{
    return 0.7
           + 0.25 * std::sin (2 * kPi * 0.031 * n + seed)
           + 0.15 * std::sin (2 * kPi * 0.077 * n + 1.3 * seed)
           + 0.10 * std::sin (2 * kPi * 0.131 * n + 0.7);
}

double twoTone (long n)
{
    return 0.6 * std::sin (2 * kPi * 0.07 * n)
           + 0.4 * std::sin (2 * kPi * 0.19 * n + 0.9);
}

template <std::size_t N>
double runAndCompare (TdfChain<N>& live, TdfChain<N>& control,
                      int length, long& counter, double seed)
{
    double worst = 0.0;
    for (int i = 0; i < length; ++i)
    {
        const double x = soundSample (counter++, seed);
        const double diff = std::fabs (live.filter (x) - control.filter (x));
        if (diff > worst)
            worst = diff;
    }
    return worst;
}

// Generic, stable sections with distinct poles and gains.
template <std::size_t N>
std::array<std::array<double, 6>, N> genericCoefficients ()
{
    std::array<std::array<double, 6>, N> c{};
    for (std::size_t j = 0; j < N; ++j)
    {
        c[j] = {{ 0.15 + 0.021 * j,
                  0.06 - 0.017 * j,
                  0.02 + 0.009 * j,
                  1.0,
                  -(0.18 + 0.071 * j),
                  0.04 + 0.037 * j }};
    }
    return c;
}

template <std::size_t N>
bool coefficientsAt (const TdfChain<N>& chain,
                     const std::array<std::array<double, 6>, N>& expected,
                     const std::array<int, N>& positionToOriginal)
{
    // getCascadeStorage is the existing public inspection entry point.
    const Iir::Cascade::Storage storage =
        const_cast<TdfChain<N>&> (chain).getCascadeStorage ();
    for (int i = 0; i < static_cast<int> (N); ++i)
    {
        const Iir::Biquad& stage = storage.stageArray[i];
        const auto& want = expected[static_cast<std::size_t> (
            positionToOriginal[i])];
        if (stage.m_a0 != want[3] || stage.m_a1 != want[4]
            || stage.m_a2 != want[5] || stage.m_b0 != want[0]
            || stage.m_b1 != want[1] || stage.m_b2 != want[2])
            return false;
    }
    return true;
}

// Independent, minimal transposed Direct Form II biquad written with
// plain doubles so the rank-deficient case has its own reference.
struct RefBiquad
{
    double b0, b1, b2, a1, a2;
    double s1 = 0.0, s2 = 0.0;

    double filter (double in)
    {
        const double out = s1 + b0 * in;
        const double nextS1 = s2 + b1 * in - a1 * out;
        const double nextS2 = b2 * in - a2 * out;
        s1 = nextS1;
        s2 = nextS2;
        return out;
    }
};

} // namespace

// ---------------------------------------------------------------- migration

static int migrationGenericChainTwoReorders ()
{
    constexpr std::size_t N = 4;
    const std::array<std::array<double, 6>, N> coeff{{
        {{0.19, 0.17, 0.09, 1.0, -0.45, 0.08}},
        {{0.35, -0.21, 0.07, 1.0, -0.12, -0.17}},
        {{0.11, 0.05, 0.02, 1.0, -0.33, 0.14}},
        {{0.27, -0.13, 0.04, 1.0, -0.61, 0.22}}
    }};
    TdfChain<N> live (coeff);
    TdfChain<N> control (coeff);

    long counter = 0;
    double worst = runAndCompare (live, control, 137, counter, 0.3);
    TASK_CHECK (worst == 0.0);

    const std::array<int, N> firstOrder{{2, 0, 3, 1}};
    const Iir::Custom::MigrationResult<N> r1 = live.migrateState (firstOrder);
    TASK_CHECK (r1.success);
    TASK_CHECK (r1.rank == static_cast<int> (2 * N));
    TASK_CHECK (std::isfinite (r1.residualNorm));
    TASK_CHECK (r1.residualNorm < 1e-10);
    for (const auto& d : r1.delays)
    {
        TASK_CHECK (std::isfinite (d[0]));
        TASK_CHECK (std::isfinite (d[1]));
    }
    TASK_CHECK (coefficientsAt (live, coeff, firstOrder));

    // A following nonzero segment of one length.
    worst = runAndCompare (live, control, 53, counter, 1.1);
    TASK_CHECK (worst < 1e-9);

    // Second reorder, indices relative to the current order, followed by
    // a subsequent nonzero segment of a different length.
    const std::array<int, N> secondOrder{{3, 2, 1, 0}};
    const Iir::Custom::MigrationResult<N> r2 = live.migrateState (secondOrder);
    TASK_CHECK (r2.success);
    TASK_CHECK (r2.rank == static_cast<int> (2 * N));
    TASK_CHECK (r2.residualNorm < 1e-10);

    std::array<int, N> positionToOriginal{};
    for (std::size_t i = 0; i < N; ++i)
        positionToOriginal[i] = firstOrder[secondOrder[i]];
    TASK_CHECK (coefficientsAt (live, coeff, positionToOriginal));

    worst = runAndCompare (live, control, 89, counter, 2.2);
    TASK_CHECK (worst < 1e-9);
    return 0;
}

template <std::size_t N>
static int migrationForSize ()
{
    const auto coeff = genericCoefficients<N> ();
    TdfChain<N> live (coeff);
    TdfChain<N> control (coeff);

    long counter = 0;
    double worst = 0.0;
    for (int i = 0; i < 47; ++i)
    {
        const double x = soundSample (counter++, 0.5);
        worst = std::max (worst,
                          std::fabs (live.filter (x) - control.filter (x)));
    }
    TASK_CHECK (worst == 0.0);

    std::array<int, N> cyclic{};
    for (std::size_t i = 0; i < N; ++i)
        cyclic[i] = static_cast<int> ((i + 1) % N);
    const auto result = live.migrateState (cyclic);
    TASK_CHECK (result.success);
    TASK_CHECK (result.rank == static_cast<int> (2 * N));
    TASK_CHECK (result.residualNorm < 1e-10);
    TASK_CHECK (coefficientsAt (live, coeff, cyclic));

    worst = 0.0;
    for (int i = 0; i < 61; ++i)
    {
        const double x = soundSample (counter++, 1.7);
        const double diff = std::fabs (live.filter (x) - control.filter (x));
        worst = std::max (worst, diff);
    }
    TASK_CHECK (worst < 1e-9);
    return 0;
}

static int migrationAllSectionCounts ()
{
    TASK_CHECK (migrationForSize<1> () == 0);
    TASK_CHECK (migrationForSize<2> () == 0);
    TASK_CHECK (migrationForSize<3> () == 0);
    TASK_CHECK (migrationForSize<4> () == 0);
    TASK_CHECK (migrationForSize<5> () == 0);
    TASK_CHECK (migrationForSize<6> () == 0);
    return 0;
}

static int migrationZeroStateAndIdentity ()
{
    constexpr std::size_t N = 3;
    const auto coeff = genericCoefficients<N> ();

    // A cold cascade migrated before any sample keeps zero delays.
    TdfChain<N> cold (coeff);
    TdfChain<N> coldControl (coeff);
    const std::array<int, N> order{{2, 1, 0}};
    const auto r = cold.migrateState (order);
    TASK_CHECK (r.success);
    TASK_CHECK (r.rank == static_cast<int> (2 * N));
    for (const auto& d : r.delays)
    {
        TASK_CHECK (std::fabs (d[0]) < 1e-14);
        TASK_CHECK (std::fabs (d[1]) < 1e-14);
    }
    double worst = 0.0;
    for (long n = 0; n < 40; ++n)
    {
        const double x = soundSample (n, 0.9);
        worst = std::max (worst,
                          std::fabs (cold.filter (x) - coldControl.filter (x)));
    }
    TASK_CHECK (worst < 1e-12);

    // Identity permutation on a live chain keeps the same states and
    // leaves the outputs identical to an untouched control.
    TdfChain<N> live (coeff);
    TdfChain<N> control (coeff);
    for (long n = 0; n < 30; ++n)
    {
        const double x = soundSample (n, 1.4);
        live.filter (x);
        control.filter (x);
    }
    const std::array<int, N> identity{{0, 1, 2}};
    const auto ri = live.migrateState (identity);
    TASK_CHECK (ri.success);
    TASK_CHECK (ri.rank == static_cast<int> (2 * N));
    worst = 0.0;
    for (long n = 30; n < 70; ++n)
    {
        const double x = soundSample (n, 1.4);
        worst = std::max (worst,
                          std::fabs (live.filter (x) - control.filter (x)));
    }
    TASK_CHECK (worst < 1e-12);
    return 0;
}

// -------------------------------------------------------- rank deficiency

static int rankDeficiencyGainThenFir ()
{
    constexpr double gain = 1.7;
    // Old order: pure gain first, then an order-2 FIR with memory.
    const std::array<std::array<double, 6>, 2> oldCoeff{{
        {{gain, 0.0, 0.0, 1.0, 0.0, 0.0}},
        {{0.4, -0.25, 0.15, 1.0, 0.0, 0.0}}
    }};
    TdfChain<2> live (oldCoeff);

    // Independent double-precision reference in the old ordering.
    RefBiquad refGain{gain, 0.0, 0.0, 0.0, 0.0};
    RefBiquad refFir{0.4, -0.25, 0.15, 0.0, 0.0};

    // Run a nonzero segment through both implementations.
    for (long n = 0; n < 40; ++n)
    {
        const double x = soundSample (n, 0.2);
        const double refOut = refFir.filter (refGain.filter (x));
        TASK_CHECK (std::fabs (live.filter (x) - refOut) < 1e-15);
    }
    // The FIR section carries a nonzero, decaying history.
    TASK_CHECK (std::fabs (refFir.s1) > 1e-8 || std::fabs (refFir.s2) > 1e-8);

    // Reorder to FIR first, gain last: rank-deficient relocation.
    const std::array<int, 2> swapped{{1, 0}};
    const auto result = live.migrateState (swapped);
    TASK_CHECK (result.success);
    TASK_CHECK (result.rank == 2); // two observable modes out of four states

    double delayNormSq = 0.0;
    for (const auto& d : result.delays)
        delayNormSq += d[0] * d[0] + d[1] * d[1];
    TASK_CHECK (delayNormSq > 1e-12); // the reordered chain keeps history

    // Minimum-norm structure for this topology: with delays ordered as
    // (FIR s1, FIR s2, gain s1, gain s2), the null space of the ZIR
    // constraints is spanned by (1,0,-g,0) and (0,1,0,-g).  The
    // minimum 2-norm feasible vector must be orthogonal to both.
    const double s1Fir = result.delays[0][0];
    const double s2Fir = result.delays[0][1];
    const double s1Gain = result.delays[1][0];
    const double s2Gain = result.delays[1][1];
    TASK_CHECK (std::fabs (s1Fir - gain * s1Gain) < 1e-11);
    TASK_CHECK (std::fabs (s2Fir - gain * s2Gain) < 1e-11);

    // Independent reference rebuilt in the new ordering and seeded with
    // the committed delay lines.
    RefBiquad newFir{0.4, -0.25, 0.15, 0.0, 0.0};
    RefBiquad newGain{gain, 0.0, 0.0, 0.0, 0.0};
    newFir.s1 = s1Fir;
    newFir.s2 = s2Fir;
    newGain.s1 = s1Gain;
    newGain.s2 = s2Gain;

    // Zero-input response must match the old order's natural decay.
    for (int t = 0; t < 8; ++t)
    {
        const double oldOut = refFir.filter (refGain.filter (0.0));
        const double newOut = newGain.filter (newFir.filter (0.0));
        TASK_CHECK (std::fabs (live.filter (0.0) - oldOut) < 1e-12);
        TASK_CHECK (std::fabs (newOut - oldOut) < 1e-12);
    }

    // Impulse continuation.
    for (int t = 0; t < 9; ++t)
    {
        const double x = (t == 0) ? 1.0 : 0.0;
        const double oldOut = refFir.filter (refGain.filter (x));
        const double newOut = newGain.filter (newFir.filter (x));
        TASK_CHECK (std::fabs (live.filter (x) - oldOut) < 1e-11);
        TASK_CHECK (std::fabs (newOut - oldOut) < 1e-11);
    }

    // Two-tone continuation.
    for (long n = 0; n < 64; ++n)
    {
        const double x = twoTone (n);
        const double oldOut = refFir.filter (refGain.filter (x));
        const double newOut = newGain.filter (newFir.filter (x));
        TASK_CHECK (std::fabs (live.filter (x) - oldOut) < 1e-10);
        TASK_CHECK (std::fabs (newOut - oldOut) < 1e-10);
    }
    return 0;
}

// --------------------------------------------------------- atomic failure

static int atomicFailureLeavesStateUntouched ()
{
    constexpr std::size_t N = 4;
    const auto coeff = genericCoefficients<N> ();
    TdfChain<N> live (coeff);
    for (long n = 0; n < 50; ++n)
        live.filter (soundSample (n, 0.4));

    // Independent instance mirrors every coefficient and live state.
    TdfChain<N> mirror = live;

    const std::array<int, N> duplicated{{0, 0, 2, 1}};
    const std::array<int, N> outOfRange{{0, 1, 4, 3}};
    const std::array<int, N> negative{{-1, 1, 2, 3}};
    const std::array<int, N>* bad[] = {&duplicated, &outOfRange, &negative};
    for (const auto* permutation : bad)
    {
        const auto result = live.migrateState (*permutation);
        TASK_CHECK (!result.success);
        TASK_CHECK (result.rank == 0);
        for (const auto& d : result.delays)
        {
            TASK_CHECK (d[0] == 0.0);
            TASK_CHECK (d[1] == 0.0);
        }

        // Coefficients untouched...
        const std::array<int, N> identity{{0, 1, 2, 3}};
        TASK_CHECK (coefficientsAt (live, coeff, identity));

        // ...and the delay lines untouched: identical operations on the
        // unchanged states must give bit-identical results.
        for (long n = 0; n < 12; ++n)
        {
            const double x = soundSample (n, 2.6);
            TASK_CHECK (live.filter (x) == mirror.filter (x));
        }
    }

    // The object still accepts a valid migration afterwards.
    const std::array<int, N> good{{2, 3, 0, 1}};
    const auto result = live.migrateState (good);
    TASK_CHECK (result.success);
    TASK_CHECK (result.rank == static_cast<int> (2 * N));
    return 0;
}

static int atomicFailureChannelsStayIndependent ()
{
    constexpr std::size_t N = 3;
    const auto coeff = genericCoefficients<N> ();
    TdfChain<N> channelA (coeff);
    TdfChain<N> controlA (coeff);
    TdfChain<N> channelB (coeff);
    TdfChain<N> controlB (coeff);

    // Two channels see different streams.
    long counter = 0;
    for (int i = 0; i < 60; ++i)
    {
        const double xA = soundSample (counter++, 0.1);
        const double xB = soundSample (counter++, 2.1);
        TASK_CHECK (channelA.filter (xA) == controlA.filter (xA));
        TASK_CHECK (channelB.filter (xB) == controlB.filter (xB));
    }

    // Only channel A is reordered.
    const std::array<int, N> order{{2, 0, 1}};
    const auto result = channelA.migrateState (order);
    TASK_CHECK (result.success);
    TASK_CHECK (result.rank == static_cast<int> (2 * N));

    for (int i = 0; i < 70; ++i)
    {
        const double xA = soundSample (counter++, 0.1);
        const double xB = soundSample (counter++, 2.1);
        const double diffA =
            std::fabs (channelA.filter (xA) - controlA.filter (xA));
        TASK_CHECK (diffA < 1e-9);
        // Channel B never migrated: its states must not have been touched.
        TASK_CHECK (channelB.filter (xB) == controlB.filter (xB));
    }
    return 0;
}

// Registration consumed by task_support/driver.c.
const struct task_case task_cases[] = {
    {"migration", "generic_chain_two_reorders",
     &migrationGenericChainTwoReorders},
    {"migration", "all_section_counts_1_to_6", &migrationAllSectionCounts},
    {"migration", "zero_state_and_identity", &migrationZeroStateAndIdentity},
    {"rank_deficiency", "gain_then_fir_min_norm_history",
     &rankDeficiencyGainThenFir},
    {"atomic_failure", "invalid_permutation_leaves_state_untouched",
     &atomicFailureLeavesStateUntouched},
    {"atomic_failure", "channel_instances_keep_independent_states",
     &atomicFailureChannelsStayIndependent}
};

const std::size_t task_case_count
    = sizeof (task_cases) / sizeof (task_cases[0]);
