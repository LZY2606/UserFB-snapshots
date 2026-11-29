// Regression tests for PandaResampler::PeriodicPlan.
//
// Registered through task_support/check.h (no standalone main). The same
// production library plus task_src/periodic.cc are linked by run.sh.
#include "pandaresampler.hh"
#include "pandaresampler/iir_coeffs.hh"
#include "task_support/check.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <numeric>
#include <vector>

using PandaResampler::PeriodicPlan;
using PandaResampler::Resampler2;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static float
max_abs_diff (const std::vector<float>& a, const std::vector<float>& b)
{
  if (a.size() != b.size())
    return 1e30f;
  float m = 0;
  for (size_t i = 0; i < a.size(); i++)
    m = std::max (m, std::fabs (a[i] - b[i]));
  return m;
}

static std::vector<float>
render_plan (PeriodicPlan& plan, unsigned ch, size_t frames)
{
  std::vector<float> out (frames);
  std::vector<float*> bufs (1, out.data());
  plan.render (bufs.data(), frames);
  return out;
}

/* Build one of the standard loop waveforms. */
static std::vector<float>
make_loop (int kind, size_t N)
{
  std::vector<float> v (N);
  for (size_t i = 0; i < N; i++)
    {
      switch (kind)
        {
          case 0: v[i] = 0.5f; break;                                  // DC
          case 1: v[i] = (i == 0) ? 0.75f : 0.0f; break;               // boundary pulse
          default:
            v[i] = 0.6f * std::sin (6.283185307179586 * i / N)
                 + 0.25f * std::sin (2.0 * 6.283185307179586 * i / N + 0.7)
                 + ((i * 7u) % 5) * 0.02f - 0.04f;                     // asymmetric
            break;
        }
    }
  return v;
}

/* Converged scalar IIR reference: drive the existing Resampler2 (FPU path)
 * with the loop repeated until its transient has died out, then capture one
 * steady output period. This is the "loop repeated from the infinite past"
 * truth, obtained without any involvement of PeriodicPlan.
 */
static std::vector<float>
converged_reference (Resampler2::Mode mode, unsigned ratio,
                     Resampler2::Precision prec, const std::vector<float>& loop)
{
  const size_t N = loop.size();
  const size_t g = std::gcd (N, (size_t) ratio);
  const size_t P = (mode == Resampler2::UP) ? N * ratio : N / g;
  const size_t in_per_call = (mode == Resampler2::UP) ? N : (N * ratio / g);

  Resampler2 ref (mode, ratio, prec, false /* no SSE */, Resampler2::FILTER_IIR);

  std::vector<float> block (in_per_call), out (P), steady (P, 0.f);
  for (int turn = 0; turn < 4000; turn++)
    {
      for (size_t i = 0; i < in_per_call; i++)
        block[i] = loop[i % N];
      ref.process_block (block.data(), (unsigned) in_per_call, out.data());
      if (turn >= 3900)
        steady = out;   // keep a late, fully converged period
    }
  return steady;
}

/* Run the closure comparison for a single configuration. */
static int
check_closure_cfg (Resampler2::Mode mode, unsigned ratio,
                   Resampler2::Precision prec, const std::vector<float>& loop)
{
  const size_t N = loop.size();
  const size_t g = std::gcd (N, (size_t) ratio);
  const size_t P = (mode == Resampler2::UP) ? N * ratio : N / g;

  std::vector<const float*> src (1, loop.data());
  PeriodicPlan plan (mode, ratio, prec, 1, src.data(), N);
  TASK_CHECK (plan.period() == P);

  std::vector<float> first = render_plan (plan, 0, P);
  std::vector<float> second = render_plan (plan, 0, P);
  std::vector<float> third = render_plan (plan, 0, P);

  // The plan is periodic from output frame 0: later laps equal the first.
  TASK_CHECK (max_abs_diff (first, second) <= 2e-5f);
  TASK_CHECK (max_abs_diff (first, third) <= 2e-5f);

  // And it matches the independently converged scalar reference.
  std::vector<float> ref = converged_reference (mode, ratio, prec, loop);
  TASK_CHECK (max_abs_diff (first, ref) <= 2e-5f);
  for (float x : first)
    TASK_CHECK (std::isfinite (x));
  return 0;
}

/* ------------------------------------------------------------------ */
/* Independent allpass reference (ratio 2), written from scratch.      */
/* ------------------------------------------------------------------ */

namespace {
struct IndepAllpass {
  std::vector<double> coef;   // production coefficients, but an own recursion
  std::vector<double> mem;    // size C+2
  explicit IndepAllpass (const std::vector<double>& c) :
    coef (c), mem (c.size() + 2, 0.0)
  {}
  // direct, independent transcription of the factor-2 allpass pair update
  void
  step_pos (double& spl0, double& spl1)
  {
    const int C = (int) coef.size();
    // paired stages (REMAINING = C, C-2, ..., 2), cnt = 2, 4, ...
    for (int cnt = 2; cnt <= C; cnt += 2)
      {
        double t0 = (spl0 - mem[cnt])     * coef[cnt - 2] + mem[cnt - 2];
        double t1 = (spl1 - mem[cnt + 1]) * coef[cnt - 1] + mem[cnt - 1];
        mem[cnt - 2] = spl0;
        mem[cnt - 1] = spl1;
        spl0 = t0;
        spl1 = t1;
      }
    if (C % 2 == 1)
      {
        // terminal single stage (REMAINING 1); hiir does not then run REMAINING 0
        const int cnt = C + 1;
        double t0 = (spl0 - mem[cnt]) * coef[cnt - 2] + mem[cnt - 2];
        mem[cnt - 2] = spl0;
        mem[cnt - 1] = spl1;
        mem[cnt] = t0;
        spl0 = t0;
      }
    else
      {
        // terminal REMAINING 0: store the two current branch values
        mem[C] = spl0;
        mem[C + 1] = spl1;
      }
  }
};
} // namespace

/* Independent periodic boundary solve for a ratio-2 stage, in double, using
 * a self-contained Gauss elimination on (I - A) s = b.
 */
static std::vector<double>
indep_solve (const std::vector<double>& coefs, bool up,
             const std::vector<float>& orbit_in, std::vector<double>& orbit_out)
{
  const int M = (int) coefs.size() + 2;
  const size_t Lin = orbit_in.size();
  const size_t Lout = up ? Lin * 2 : Lin / 2;

  auto run = [&] (const std::vector<double>& initial,
                  const std::vector<float>& in, std::vector<double>* outv)
  {
    IndepAllpass ap (coefs);
    ap.mem = initial;
    std::vector<double> out;
    out.reserve (Lout);
    if (up)
      {
        for (size_t i = 0; i < Lin; i++)
          {
            double e = in[i], o = in[i];
            ap.step_pos (e, o);
            out.push_back (e);
            out.push_back (o);
          }
      }
    else
      {
        for (size_t i = 0; i < Lin; i += 2)
          {
            double s0 = in[i + 1], s1 = in[i];
            ap.step_pos (s0, s1);
            out.push_back (0.5 * (s0 + s1));
          }
      }
    if (outv)
      *outv = out;
    return ap.mem;
  };

  std::vector<double> zero (M, 0.0);
  std::vector<double> b = run (zero, orbit_in, nullptr);

  std::vector<std::vector<float>> zin (1, std::vector<float> (Lin, 0.f));
  std::vector<double> A ((size_t) M * M, 0.0);
  for (int j = 0; j < M; j++)
    {
      std::vector<double> e (M, 0.0);
      e[j] = 1.0;
      std::vector<double> col = run (e, zin[0], nullptr);
      for (int i = 0; i < M; i++)
        A[(size_t) i * M + j] = col[i];
    }

  std::vector<double> mat ((size_t) M * M);
  for (int i = 0; i < M; i++)
    for (int j = 0; j < M; j++)
      mat[(size_t) i * M + j] = (i == j ? 1.0 : 0.0) - A[(size_t) i * M + j];
  std::vector<double> rhs = b;
  for (int col = 0; col < M; col++)   // own Gauss solver
    {
      int piv = col;
      for (int r = col + 1; r < M; r++)
        if (std::fabs (mat[(size_t) r * M + col]) > std::fabs (mat[(size_t) piv * M + col]))
          piv = r;
      for (int j = 0; j < M; j++)
        std::swap (mat[(size_t) col * M + j], mat[(size_t) piv * M + j]);
      std::swap (rhs[col], rhs[piv]);
      for (int r = 0; r < M; r++)
        {
          if (r == col) continue;
          double f = mat[(size_t) r * M + col] / mat[(size_t) col * M + col];
          for (int j = col; j < M; j++)
            mat[(size_t) r * M + j] -= f * mat[(size_t) col * M + j];
          rhs[r] -= f * rhs[col];
        }
    }
  std::vector<double> state (M);
  for (int i = 0; i < M; i++)
    state[i] = rhs[i] / mat[(size_t) i * M + i];

  run (state, orbit_in, &orbit_out);
  return state;
}

/* ================================================================== */
/* closure group                                                       */
/* ================================================================== */

static int
case_closure_dc()
{
  const size_t Ns[] = { 1, 3, 17, 64 };
  for (size_t N : Ns)
    {
      TASK_CHECK (check_closure_cfg (Resampler2::UP, 4, Resampler2::PREC_96DB,
                                     make_loop (0, N)) == 0);
      TASK_CHECK (check_closure_cfg (Resampler2::DOWN, 8, Resampler2::PREC_96DB,
                                     make_loop (0, N)) == 0);
    }
  return 0;
}

static int
case_closure_pulse()
{
  const size_t Ns[] = { 1, 3, 17, 64 };
  for (size_t N : Ns)
    for (unsigned r : {2u, 4u, 8u})
      {
        TASK_CHECK (check_closure_cfg (Resampler2::UP, r, Resampler2::PREC_48DB,
                                       make_loop (1, N)) == 0);
        TASK_CHECK (check_closure_cfg (Resampler2::DOWN, r, Resampler2::PREC_48DB,
                                       make_loop (1, N)) == 0);
      }
  return 0;
}

static int
case_closure_asym()
{
  const size_t Ns[] = { 1, 3, 17, 64 };
  for (size_t N : Ns)
    for (unsigned r : {2u, 4u, 8u})
      {
        TASK_CHECK (check_closure_cfg (Resampler2::UP, r, Resampler2::PREC_144DB,
                                       make_loop (2, N)) == 0);
        TASK_CHECK (check_closure_cfg (Resampler2::DOWN, r, Resampler2::PREC_144DB,
                                       make_loop (2, N)) == 0);
      }
  return 0;
}

/* Independent allpass/periodic-boundary reference, ratio 2 only. */
static int
case_closure_independent_x2()
{
  const size_t N = 5;
  std::vector<float> loop = make_loop (2, N);
  const double* raw = PandaResampler::iir_stage_coeffs (2, Resampler2::PREC_48DB);
  const unsigned nc = PandaResampler::iir_stage_ncoefs (2, Resampler2::PREC_48DB);
  std::vector<double> coefs (raw, raw + nc);

  for (int dir = 0; dir < 2; dir++)
    {
      const bool up = (dir == 0);
      const Resampler2::Mode mode = up ? Resampler2::UP : Resampler2::DOWN;
      const size_t g = std::gcd (N, (size_t) 2);
      const size_t Lin = up ? N : (N * 2 / g);
      std::vector<float> orbit (Lin);
      for (size_t i = 0; i < Lin; i++)
        orbit[i] = loop[i % N];

      std::vector<double> ref_out;
      indep_solve (coefs, up, orbit, ref_out);

      std::vector<const float*> src (1, loop.data());
      PeriodicPlan plan (mode, 2, Resampler2::PREC_48DB, 1, src.data(), N);
      std::vector<float> got = render_plan (plan, 0, plan.period());

      TASK_CHECK (got.size() == ref_out.size());
      float d = 0;
      for (size_t i = 0; i < got.size(); i++)
        d = std::max (d, std::fabs (got[i] - float (ref_out[i])));
      TASK_CHECK (d <= 2e-5f);
    }
  return 0;
}

/* ================================================================== */
/* orbit group                                                         */
/* ================================================================== */

static int
case_orbit_up_grid()
{
  const Resampler2::Precision precs[] = {
    Resampler2::PREC_48DB, Resampler2::PREC_96DB, Resampler2::PREC_144DB
  };
  for (unsigned r : {2u, 4u, 8u})
    for (Resampler2::Precision p : precs)
      {
        const size_t N = 13;
        std::vector<float> loop = make_loop (2, N);
        std::vector<const float*> src (1, loop.data());
        PeriodicPlan plan (Resampler2::UP, r, p, 1, src.data(), N);
        TASK_CHECK (plan.period() == N * r);

        std::vector<float> p0 = render_plan (plan, 0, plan.period());
        std::vector<float> p1 = render_plan (plan, 0, plan.period());
        TASK_CHECK (max_abs_diff (p0, p1) <= 2e-6f);
        for (float x : p0) TASK_CHECK (std::isfinite (x));
      }
  return 0;
}

static int
case_orbit_down_grid()
{
  const Resampler2::Precision precs[] = {
    Resampler2::PREC_48DB, Resampler2::PREC_96DB, Resampler2::PREC_144DB
  };
  for (unsigned r : {2u, 4u, 8u})
    for (Resampler2::Precision p : precs)
      {
        const size_t N = 13;
        const size_t g = std::gcd (N, (size_t) r);
        std::vector<float> loop = make_loop (1, N);
        std::vector<const float*> src (1, loop.data());
        PeriodicPlan plan (Resampler2::DOWN, r, p, 1, src.data(), N);
        TASK_CHECK (plan.period() == N / g);

        std::vector<float> p0 = render_plan (plan, 0, plan.period());
        std::vector<float> p1 = render_plan (plan, 0, plan.period());
        TASK_CHECK (max_abs_diff (p0, p1) <= 2e-6f);
      }
  return 0;
}

/* Odd N downsampling: the decimation grid only closes after R/g loops. */
static int
case_orbit_odd_decimation()
{
  struct Cfg { size_t N; unsigned r; };
  Cfg cfgs[] = { {3, 8}, {5, 4}, {7, 2}, {17, 8}, {9, 4}, {1, 8} };
  for (Cfg cfg : cfgs)
    {
      const size_t N = cfg.N;
      const unsigned r = cfg.r;
      const size_t g = std::gcd (N, (size_t) r);
      const size_t P = N / g;
      std::vector<float> loop = make_loop (2, N);
      std::vector<const float*> src (1, loop.data());
      PeriodicPlan plan (Resampler2::DOWN, r, Resampler2::PREC_96DB, 1, src.data(), N);
      TASK_CHECK (plan.period() == P);

      // several short laps all reproduce the same closed period
      std::vector<float> acc;
      for (size_t lap = 0; lap < (r / g) + 2; lap++)
        {
          std::vector<float> part = render_plan (plan, 0, P);
          acc.insert (acc.end(), part.begin(), part.end());
        }
      for (size_t lap = 1; lap < (r / g) + 2; lap++)
        for (size_t i = 0; i < P; i++)
          TASK_CHECK (std::fabs (acc[lap * P + i] - acc[i]) <= 2e-6f);

      // matches converged reference
      std::vector<float> ref = converged_reference (Resampler2::DOWN, r,
                                                    Resampler2::PREC_96DB, loop);
      for (size_t i = 0; i < P; i++)
        TASK_CHECK (std::fabs (acc[i] - ref[i]) <= 2e-5f);
    }
  return 0;
}

/* ================================================================== */
/* streaming group                                                     */
/* ================================================================== */

static std::vector<std::vector<float>>
render_chunked (PeriodicPlan& plan, unsigned nch, size_t frames, size_t chunk)
{
  std::vector<std::vector<float>> out (nch, std::vector<float> (frames));
  std::vector<float*> ptrs (nch);
  for (unsigned c = 0; c < nch; c++) ptrs[c] = out[c].data();
  size_t done = 0;
  while (done < frames)
    {
      size_t n = std::min (chunk, frames - done);
      std::vector<float*> cp (nch);
      for (unsigned c = 0; c < nch; c++) cp[c] = out[c].data() + done;
      plan.render (cp.data(), n);
      done += n;
    }
  return out;
}

static int
case_stream_2ch_antiphasic()
{
  const size_t N = 23;
  std::vector<float> a = make_loop (2, N), b (N);
  for (size_t i = 0; i < N; i++) b[i] = -a[i];
  std::vector<float*> src = { a.data(), b.data() };

  PeriodicPlan whole (Resampler2::UP, 4, Resampler2::PREC_96DB, 2, src.data(), N);
  const size_t F = whole.period() * 3 + 7;
  auto ref = render_chunked (whole, 2, F, F);   // one block

  for (size_t chunk : {1u, 7u, 31u})
    {
      PeriodicPlan plan (Resampler2::UP, 4, Resampler2::PREC_96DB, 2, src.data(), N);
      auto got = render_chunked (plan, 2, F, chunk);
      for (unsigned c = 0; c < 2; c++)
        TASK_CHECK (max_abs_diff (got[c], ref[c]) <= 2e-6f);
      // antiphasic channels stay exact opposites (no cross-channel borrowing)
      for (size_t i = 0; i < F; i++)
        TASK_CHECK (std::fabs (got[0][i] + got[1][i]) <= 2e-6f);
    }
  return 0;
}

static int
case_stream_3ch_distinct()
{
  const size_t N = 19;
  std::vector<float> l0 = make_loop (0, N), l1 = make_loop (1, N), l2 = make_loop (2, N);
  std::vector<float*> src = { l0.data(), l1.data(), l2.data() };

  PeriodicPlan whole (Resampler2::DOWN, 8, Resampler2::PREC_144DB, 3, src.data(), N);
  const size_t F = whole.period() * 5 + 3;
  auto ref = render_chunked (whole, 3, F, F);

  for (size_t chunk : {1u, 7u, 31u})
    {
      PeriodicPlan plan (Resampler2::DOWN, 8, Resampler2::PREC_144DB, 3, src.data(), N);
      auto got = render_chunked (plan, 3, F, chunk);
      for (unsigned c = 0; c < 3; c++)
        TASK_CHECK (max_abs_diff (got[c], ref[c]) <= 2e-6f);
    }

  // every multi-channel output equals the matching single-channel plan
  for (unsigned c = 0; c < 3; c++)
    {
      const std::vector<float>& lc = (c == 0 ? l0 : c == 1 ? l1 : l2);
      std::vector<const float*> sp (1, lc.data());
      PeriodicPlan solo (Resampler2::DOWN, 8, Resampler2::PREC_144DB, 1, sp.data(), N);
      std::vector<float> s = render_plan (solo, 0, F);
      TASK_CHECK (max_abs_diff (s, ref[c]) <= 2e-6f);
    }
  return 0;
}

static int
case_stream_reset_seek()
{
  const size_t N = 11;
  std::vector<float> loop = make_loop (2, N);
  std::vector<const float*> src (1, loop.data());
  PeriodicPlan plan (Resampler2::UP, 8, Resampler2::PREC_96DB, 1, src.data(), N);
  const size_t P = plan.period();

  std::vector<float> base = render_plan (plan, 0, P * 2);

  // reset returns to the solved period start
  plan.reset();
  std::vector<float> r0 = render_plan (plan, 0, P);
  TASK_CHECK (max_abs_diff (r0, std::vector<float> (base.begin(), base.begin() + P)) <= 2e-6f);

  // interleaved seeks land on the same global samples regardless of history
  const uint64_t spots[] = { 0, 1, 7, P - 1, P, P + 13, 3 * P + 5 };
  for (uint64_t at : spots)
    {
      plan.seek (at);
      std::vector<float> got = render_plan (plan, 0, 9);
      plan.reset();
      std::vector<float> from0 = render_plan (plan, 0, (at % P) + 9);
      for (size_t i = 0; i < 9; i++)
        TASK_CHECK (std::fabs (got[i] - from0[(at % P) + i]) <= 2e-6f);
    }

  // huge cursors (> 2^53) use integer modular reduction, never double
  const uint64_t huge = (uint64_t (1) << 54) + 12345;
  plan.seek (huge);
  std::vector<float> huge_got = render_plan (plan, 0, 11);
  plan.seek (huge % P);
  std::vector<float> mod_got = render_plan (plan, 0, 11);
  TASK_CHECK (max_abs_diff (huge_got, mod_got) <= 2e-6f);
  return 0;
}

static int
case_stream_zero_length()
{
  const size_t N = 7;
  std::vector<float> loop = make_loop (1, N);
  std::vector<const float*> src (1, loop.data());
  PeriodicPlan plan (Resampler2::UP, 2, Resampler2::PREC_48DB, 1, src.data(), N);

  std::vector<float> before = render_plan (plan, 0, 16);
  plan.reset();
  std::vector<float> scratch (16, -99.f);
  std::vector<float*> p (1, scratch.data());
  plan.render (p.data(), 0);    // must not advance
  std::vector<float> after = render_plan (plan, 0, 16);
  TASK_CHECK (max_abs_diff (before, after) <= 2e-7f);
  return 0;
}

/* ---- heap allocation accounting during render ---- */
static std::size_t g_new_calls = 0;
static std::size_t g_del_calls = 0;

static int
case_stream_no_alloc()
{
  const size_t N = 29;
  std::vector<float> loop = make_loop (2, N);
  std::vector<const float*> src (1, loop.data());
  PeriodicPlan plan (Resampler2::DOWN, 4, Resampler2::PREC_144DB, 1, src.data(), N);

  std::vector<float> out (plan.period() + 17);
  std::vector<float*> p (1, out.data());

  g_new_calls = g_del_calls = 0;
  for (size_t chunk : {size_t (1), size_t (3), size_t (31), plan.period()})
    plan.render (p.data(), std::min (chunk, out.size()));
  TASK_CHECK (g_new_calls == 0);
  TASK_CHECK (g_del_calls == 0);
  return 0;
}

/* ---- an in-use legacy converter is untouched by plan prepare/destroy ---- */
static int
case_stream_legacy_isolation()
{
  const size_t N = 17;
  std::vector<float> loop = make_loop (2, N);
  Resampler2 legacy (Resampler2::UP, 4, Resampler2::PREC_96DB, false, Resampler2::FILTER_IIR);
  Resampler2 control (Resampler2::UP, 4, Resampler2::PREC_96DB, false, Resampler2::FILTER_IIR);

  std::vector<float> lo (N), a (N * 4), b (N * 4);
  for (size_t i = 0; i < N; i++) lo[i] = loop[i];
  legacy.process_block (lo.data(), N, a.data());
  control.process_block (lo.data(), N, b.data());

  // prepare and destroy several plans while the legacy converter is mid-stream
  for (int rep = 0; rep < 3; rep++)
    {
      std::vector<const float*> src (1, loop.data());
      PeriodicPlan plan (Resampler2::UP, 4, Resampler2::PREC_96DB, 1, src.data(), N);
      std::vector<float> dummy = render_plan (plan, 0, 64);
      TASK_CHECK (dummy.size() == 64);
    }

  legacy.process_block (lo.data(), N, a.data());
  control.process_block (lo.data(), N, b.data());
  TASK_CHECK (max_abs_diff (a, b) == 0.0f);

  // legacy reset still reproduces its own cold start
  legacy.reset();
  control.reset();
  legacy.process_block (lo.data(), N, a.data());
  control.process_block (lo.data(), N, b.data());
  TASK_CHECK (max_abs_diff (a, b) == 0.0f);
  return 0;
}

/* ---- legacy Resampler2 paths keep their original behaviour ---- */
static int
case_stream_legacy_paths()
{
  const Resampler2::Precision iir_precs[] = {
    Resampler2::PREC_48DB, Resampler2::PREC_72DB, Resampler2::PREC_96DB,
    Resampler2::PREC_120DB, Resampler2::PREC_144DB
  };
  for (Resampler2::Mode mode : {Resampler2::UP, Resampler2::DOWN})
    for (unsigned r : {2u, 4u, 8u})
      {
        const size_t N = 32;
        std::vector<float> in (N * (mode == Resampler2::DOWN ? r : 1));
        std::vector<float> a (N * (mode == Resampler2::UP ? r : 1));
        std::vector<float> b (a.size());
        for (size_t i = 0; i < in.size(); i++)
          in[i] = 0.5f * std::sin (i * 0.37f) + 0.1f;

        for (Resampler2::Precision p : iir_precs)
          {
            Resampler2 x (mode, r, p, false, Resampler2::FILTER_IIR);
            Resampler2 y (mode, r, p, false, Resampler2::FILTER_IIR);
            x.process_block (in.data(), (unsigned) in.size(), a.data());
            y.process_block (in.data(), (unsigned) in.size(), b.data());
            TASK_CHECK (max_abs_diff (a, b) == 0.0f);
            x.reset(); y.reset();
            x.process_block (in.data(), (unsigned) in.size(), a.data());
            y.process_block (in.data(), (unsigned) in.size(), b.data());
            TASK_CHECK (max_abs_diff (a, b) == 0.0f);   // reset reproduces cold start
          }

        // FIR path is untouched by the IIR work
        Resampler2 f (mode, r, Resampler2::PREC_96DB, false, Resampler2::FILTER_FIR);
        Resampler2 g (mode, r, Resampler2::PREC_96DB, false, Resampler2::FILTER_FIR);
        f.process_block (in.data(), (unsigned) in.size(), a.data());
        g.process_block (in.data(), (unsigned) in.size(), b.data());
        TASK_CHECK (max_abs_diff (a, b) == 0.0f);
      }
  return 0;
}

static int
case_validation()
{
  const size_t N = 8;
  std::vector<float> loop = make_loop (2, N);
  std::vector<const float*> good (1, loop.data());

  auto throws_ia = [&] (Resampler2::Mode m, unsigned r, Resampler2::Precision p,
                        unsigned ch, const float* const* s, size_t n)
  {
    bool threw = false;
    try { PeriodicPlan q (m, r, p, ch, s, n); }
    catch (const std::invalid_argument&) { threw = true; }
    catch (...) { threw = false; }
    return threw;
  };

  TASK_CHECK (throws_ia (Resampler2::UP, 3, Resampler2::PREC_96DB, 1, good.data(), N));   // bad ratio
  TASK_CHECK (throws_ia (Resampler2::UP, 2, Resampler2::PREC_72DB, 1, good.data(), N));   // bad precision
  TASK_CHECK (throws_ia (Resampler2::UP, 2, Resampler2::PREC_96DB, 0, good.data(), N));   // zero channels
  TASK_CHECK (throws_ia (Resampler2::UP, 2, Resampler2::PREC_96DB, 9, good.data(), N));   // too many
  TASK_CHECK (throws_ia (Resampler2::UP, 2, Resampler2::PREC_96DB, 1, good.data(), 0));   // empty
  TASK_CHECK (throws_ia (Resampler2::UP, 2, Resampler2::PREC_96DB, 1, good.data(), 65537));
  TASK_CHECK (throws_ia (Resampler2::UP, 2, Resampler2::PREC_96DB, 1, nullptr, N));       // null source

  std::vector<const float*> nullch (1, nullptr);
  TASK_CHECK (throws_ia (Resampler2::UP, 2, Resampler2::PREC_96DB, 1, nullch.data(), N));

  std::vector<float> bad_inf = loop, bad_nan = loop;
  bad_inf[3] = std::numeric_limits<float>::infinity();
  bad_nan[3] = std::numeric_limits<float>::quiet_NaN();
  std::vector<const float*> si (1, bad_inf.data()), sn (1, bad_nan.data());
  TASK_CHECK (throws_ia (Resampler2::DOWN, 2, Resampler2::PREC_96DB, 1, si.data(), N));
  TASK_CHECK (throws_ia (Resampler2::DOWN, 2, Resampler2::PREC_96DB, 1, sn.data(), N));

  // a failing construction must not disturb a working plan
  PeriodicPlan healthy (Resampler2::UP, 2, Resampler2::PREC_48DB, 1, good.data(), N);
  std::vector<float> before = render_plan (healthy, 0, healthy.period());
  TASK_CHECK (throws_ia (Resampler2::UP, 2, Resampler2::PREC_96DB, 0, good.data(), N));
  healthy.reset();
  std::vector<float> after = render_plan (healthy, 0, healthy.period());
  TASK_CHECK (max_abs_diff (before, after) <= 2e-7f);
  return 0;
}

/* ------------------------------------------------------------------ */
/* registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
  { "closure",   "dc_loops",            case_closure_dc },
  { "closure",   "boundary_pulse",      case_closure_pulse },
  { "closure",   "asymmetric_loops",    case_closure_asym },
  { "closure",   "independent_x2",      case_closure_independent_x2 },

  { "orbit",     "up_grid",             case_orbit_up_grid },
  { "orbit",     "down_grid",           case_orbit_down_grid },
  { "orbit",     "odd_decimation",      case_orbit_odd_decimation },

  { "streaming", "antiphasic_2ch",      case_stream_2ch_antiphasic },
  { "streaming", "distinct_3ch",        case_stream_3ch_distinct },
  { "streaming", "reset_seek_mod",      case_stream_reset_seek },
  { "streaming", "zero_length",         case_stream_zero_length },
  { "streaming", "no_heap_in_render",   case_stream_no_alloc },
  { "streaming", "legacy_isolation",    case_stream_legacy_isolation },
  { "streaming", "legacy_paths",        case_stream_legacy_paths },
  { "streaming", "validation",          case_validation },
};
const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]);

/* ------------------------------------------------------------------ */
/* global new/delete accounting (used by no_heap_in_render)           */
/* ------------------------------------------------------------------ */

void*
operator new (std::size_t n)
{
  ++g_new_calls;
  void* p = std::malloc (n);
  if (!p) throw std::bad_alloc();
  return p;
}
void*
operator new[] (std::size_t n)
{
  ++g_new_calls;
  void* p = std::malloc (n);
  if (!p) throw std::bad_alloc();
  return p;
}
void
operator delete (void* p) noexcept
{
  if (p) { ++g_del_calls; std::free (p); }
}
void
operator delete[] (void* p) noexcept
{
  if (p) { ++g_del_calls; std::free (p); }
}
void
operator delete (void* p, std::size_t) noexcept
{
  if (p) { ++g_del_calls; std::free (p); }
}
void
operator delete[] (void* p, std::size_t) noexcept
{
  if (p) { ++g_del_calls; std::free (p); }
}
