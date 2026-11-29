// This Source Code Form is licensed MPL-2.0: http://mozilla.org/MPL/2.0
//
// PeriodicPlan implementation.
//
// The plan drives the *real* production scalar IIR engines
// (hiir::Upsampler2xFpu / hiir::Downsampler2xFpu, built from the shared
// coefficient tables in iir_coeffs.hh) and solves the periodic boundary
// equations of their actual state topology. For every stage the orbit
// monodromy is measured through the production engine itself, so the solved
// initial state is the fixed point of the exact recursion that render()
// runs: after one closed orbit every stage memory is back at its start.
//
// There is no warm-up, no iteration to a threshold and no output table that
// render() could look up; render() performs the live IIR recursion.
#include "pandaresampler.hh"
#include "pandaresampler/iir_coeffs.hh"
#include "pandaresampler/hiir/StageDataFpu.h"
#include "pandaresampler/hiir/Upsampler2xFpu.h"
#include "pandaresampler/hiir/Downsampler2xFpu.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace PandaResampler {

/* ------------------------------------------------------------------ */
/* Runtime wrapper around one concrete production hiir allpass engine */
/* ------------------------------------------------------------------ */

class IirStage {
public:
  virtual ~IirStage() = default;
  virtual int  state_size() const = 0;                       // NBR_COEFS + 2
  virtual void get_state (float *mem) const = 0;
  virtual void set_state (const float *mem) = 0;
  virtual void clear() = 0;
  virtual void up_step (float &out0, float &out1, float input) = 0;
  virtual float down_step (float in0, float in1) = 0;
};

template<int NC, bool UP>
class HiirStage final : public IirStage {
  using Ups = hiir::Upsampler2xFpu<NC>;
  using Downs = hiir::Downsampler2xFpu<NC>;
  using Mem = std::conditional_t<UP, Ups, Downs>;
  Mem engine_;
public:
  explicit HiirStage (const double *coefs)
  {
    engine_.set_coefs (coefs);
  }
  int
  state_size() const override
  {
    return NC + 2;
  }
  void
  get_state (float *mem) const override
  {
    const auto *f = engine_.filter_state();
    for (int i = 0; i < NC + 2; i++)
      mem[i] = f[i]._mem;
  }
  void
  set_state (const float *mem) override
  {
    auto *f = engine_.filter_state();
    for (int i = 0; i < NC + 2; i++)
      f[i]._mem = mem[i];
  }
  void
  clear() override
  {
    engine_.clear_buffers();
  }
  void
  up_step (float &out0, float &out1, float input) override
  {
    if constexpr (UP)
      engine_.process_sample (out0, out1, input);
  }
  float
  down_step (float in0, float in1) override
  {
    if constexpr (!UP)
      {
        const float pair[2] = { in0, in1 };
        return engine_.process_sample (pair);
      }
    return 0.0f;
  }
};

static std::unique_ptr<IirStage>
make_iir_stage (bool up, unsigned stage_ratio, unsigned precision)
{
  const unsigned nc = iir_stage_ncoefs (stage_ratio, precision);
  const double *coefs = iir_stage_coeffs (stage_ratio, precision);
  if (!coefs || nc == 0)
    throw std::invalid_argument ("PandaResampler::PeriodicPlan: unsupported IIR configuration");

  auto mk = [nc, coefs, up] () -> std::unique_ptr<IirStage> {
    // NC values actually produced by iir_stage_ncoefs(): 1, 2, 3, 5, 6, 9
    if (up)
      {
        switch (nc)
          {
            case 1: return std::make_unique<HiirStage<1, true>>  (coefs);
            case 2: return std::make_unique<HiirStage<2, true>>  (coefs);
            case 3: return std::make_unique<HiirStage<3, true>>  (coefs);
            case 5: return std::make_unique<HiirStage<5, true>>  (coefs);
            case 6: return std::make_unique<HiirStage<6, true>>  (coefs);
            case 9: return std::make_unique<HiirStage<9, true>>  (coefs);
          }
      }
    else
      {
        switch (nc)
          {
            case 1: return std::make_unique<HiirStage<1, false>> (coefs);
            case 2: return std::make_unique<HiirStage<2, false>> (coefs);
            case 3: return std::make_unique<HiirStage<3, false>> (coefs);
            case 5: return std::make_unique<HiirStage<5, false>> (coefs);
            case 6: return std::make_unique<HiirStage<6, false>> (coefs);
            case 9: return std::make_unique<HiirStage<9, false>> (coefs);
          }
      }
    throw std::invalid_argument ("PandaResampler::PeriodicPlan: bad stage order");
  };
  return mk();
}

/* ------------------------------------------------------------------ */
/* Periodic fixed point solver                                         */
/* ------------------------------------------------------------------ */

/* Feed one complete orbit through an engine.
 *  - UP engine:   Lin invocations (1 in -> 2 out), output has 2*Lin frames
 *  - DOWN engine: Lin/2 invocations (2 in -> 1 out), output has Lin/2 frames
 */
static void
run_orbit (IirStage& stage, bool up, const float *in, size_t Lin, float *out)
{
  if (up)
    {
      for (size_t i = 0; i < Lin; i++)
        stage.up_step (out[2 * i], out[2 * i + 1], in[i]);
    }
  else
    {
      const size_t nout = Lin / 2;
      for (size_t i = 0; i < nout; i++)
        out[i] = stage.down_step (in[2 * i], in[2 * i + 1]);
    }
}

/* Solve the periodic boundary equation of one stage for one channel.
 *
 * With the periodic input orbit `in` (Lin frames) the engine state evolves
 * as s' = A*s + b (linear allpass recursion). The seamless loop requires
 * s' = s, hence (I - A) * s = b. A and b are measured through the actual
 * production engine (same coefficients, same state topology, same float
 * recursion) and the small system is inverted in double precision.
 */
static std::vector<float>
solve_periodic_state (IirStage& stage, bool up, const std::vector<float>& in,
                      std::vector<float>& solved_out)
{
  const size_t Lin = in.size();
  const size_t Lout = up ? Lin * 2 : Lin / 2;
  const int M = stage.state_size();

  /* b: zero-state response of the real periodic input */
  std::vector<double> b (M);
  std::vector<float>  zout (Lout);
  stage.clear();
  run_orbit (stage, up, in.data(), Lin, zout.data());
  {
    std::vector<float> mf (M);
    stage.get_state (mf.data());
    for (int i = 0; i < M; i++)
      b[i] = mf[i];
  }

  /* A: orbit monodromy, one unit-vector state column at a time, zero input */
  std::vector<double> A ((size_t) M * M, 0.0);
  std::vector<float> zero_in (Lin, 0.0f), discard (Lout), unit (M, 0.0f), mf (M);
  for (int j = 0; j < M; j++)
    {
      stage.clear();
      std::fill (unit.begin(), unit.end(), 0.0f);
      unit[j] = 1.0f;
      stage.set_state (unit.data());
      run_orbit (stage, up, zero_in.data(), Lin, discard.data());
      stage.get_state (mf.data());
      for (int i = 0; i < M; i++)
        A[(size_t) i * M + j] = mf[i];
    }

  /* Build mat = I - A and solve mat * s = b (Gauss, partial pivoting) */
  std::vector<double> mat ((size_t) M * M);
  for (int i = 0; i < M; i++)
    for (int j = 0; j < M; j++)
      mat[(size_t) i * M + j] = (i == j ? 1.0 : 0.0) - A[(size_t) i * M + j];

  std::vector<double> rhs = b;
  for (int col = 0; col < M; col++)
    {
      int piv = col;
      double best = std::fabs (mat[(size_t) col * M + col]);
      for (int r = col + 1; r < M; r++)
        {
          double v = std::fabs (mat[(size_t) r * M + col]);
          if (v > best) { best = v; piv = r; }
        }
      if (best < 1e-12)
        throw std::invalid_argument ("PandaResampler::PeriodicPlan: singular periodic boundary system");
      if (piv != col)
        {
          for (int j = 0; j < M; j++)
            std::swap (mat[(size_t) col * M + j], mat[(size_t) piv * M + j]);
          std::swap (rhs[col], rhs[piv]);
        }
      double pivval = mat[(size_t) col * M + col];
      for (int r = 0; r < M; r++)
        {
          if (r == col)
            continue;
          double f = mat[(size_t) r * M + col] / pivval;
          for (int j = col; j < M; j++)
            mat[(size_t) r * M + j] -= f * mat[(size_t) col * M + j];
          rhs[r] -= f * rhs[col];
        }
    }
  std::vector<float> state (M);
  for (int i = 0; i < M; i++)
    state[i] = float (rhs[i] / mat[(size_t) i * M + i]);

  /* Install the solved state and produce the seamless output orbit */
  stage.set_state (state.data());
  solved_out.assign (Lout, 0.0f);
  run_orbit (stage, up, in.data(), Lin, solved_out.data());

  /* Closure: after the orbit the real recursion must be back at the state */
  std::vector<float> after (M);
  stage.get_state (after.data());
  double resid = 0;
  for (int i = 0; i < M; i++)
    resid = std::max (resid, double (std::fabs (after[i] - state[i])));
  if (resid > 1e-5)
    throw std::invalid_argument ("PandaResampler::PeriodicPlan: periodic boundary does not close");

  return state;
}

/* ------------------------------------------------------------------ */
/* Per-channel streaming machinery                                     */
/* ------------------------------------------------------------------ */

struct StageStream {
  std::unique_ptr<IirStage> engine;
  bool                      up;
  float                     up_buf[2];   // UP: two outputs per consumed input
  int                       up_have = 0;
  int                       up_idx = 0;
};

struct ChannelCtx {
  const float              *src = nullptr;   // points into Plan-owned copy
  size_t                    n = 0;
  std::vector<StageStream>  stages;
  std::vector<std::vector<float>> init_states; // solved state per stage
  uint64_t                  src_cursor = 0;

  void
  reset_states()
  {
    for (size_t k = 0; k < stages.size(); k++)
      {
        stages[k].engine->set_state (init_states[k].data());
        stages[k].up_have = 0;
        stages[k].up_idx = 0;
      }
    src_cursor = 0;
  }

  float
  pull_source()
  {
    float v = src[src_cursor % n];
    src_cursor++;
    return v;
  }

  /* one output sample from stage k (stage 0's upstream is the source) */
  float
  stage_output (size_t k)
  {
    StageStream &s = stages[k];
    if (s.up)
      {
        if (s.up_have == 0)
          {
            float in = (k == 0) ? pull_source() : stage_output (k - 1);
            s.engine->up_step (s.up_buf[0], s.up_buf[1], in);
            s.up_have = 2;
            s.up_idx = 0;
          }
        float v = s.up_buf[s.up_idx];
        s.up_idx++;
        s.up_have--;
        return v;
      }
    float a = (k == 0) ? pull_source() : stage_output (k - 1);
    float b = (k == 0) ? pull_source() : stage_output (k - 1);
    return s.engine->down_step (a, b);
  }
};

/* ------------------------------------------------------------------ */
/* PeriodicPlan::Impl                                                  */
/* ------------------------------------------------------------------ */

class PeriodicPlan::Impl {
public:
  Resampler2::Mode      mode;
  uint                  ratio;
  Resampler2::Precision precision;
  uint                  nch;
  size_t                N;
  size_t                g;
  size_t                P;
  bool                  up;
  std::vector<std::vector<float>> source;   // planar copy, nch x N
  std::vector<ChannelCtx>          channels;
  uint64_t              pos = 0;
  float                 seek_dummy[8];

  Impl (Resampler2::Mode mode_, uint ratio_, Resampler2::Precision precision_,
        uint n_channels, const float * const *src, size_t frames)
  {
    /* ---- validate everything before touching any resource ---- */
    if (mode_ != Resampler2::UP && mode_ != Resampler2::DOWN)
      throw std::invalid_argument ("PandaResampler::PeriodicPlan: bad mode");
    if (ratio_ != 2 && ratio_ != 4 && ratio_ != 8)
      throw std::invalid_argument ("PandaResampler::PeriodicPlan: ratio must be 2, 4 or 8");
    if (precision_ != Resampler2::PREC_48DB &&
        precision_ != Resampler2::PREC_96DB &&
        precision_ != Resampler2::PREC_144DB)
      throw std::invalid_argument ("PandaResampler::PeriodicPlan: unsupported precision");
    if (n_channels < 1 || n_channels > 8)
      throw std::invalid_argument ("PandaResampler::PeriodicPlan: channel count must be 1..8");
    if (frames < 1 || frames > 65536)
      throw std::invalid_argument ("PandaResampler::PeriodicPlan: frame count must be 1..65536");
    if (!src)
      throw std::invalid_argument ("PandaResampler::PeriodicPlan: null source");
    for (uint c = 0; c < n_channels; c++)
      {
        if (!src[c])
          throw std::invalid_argument ("PandaResampler::PeriodicPlan: null source channel");
        for (size_t i = 0; i < frames; i++)
          {
            if (!std::isfinite (src[c][i]))
              throw std::invalid_argument ("PandaResampler::PeriodicPlan: non-finite input sample");
          }
      }

    mode = mode_;
    ratio = ratio_;
    precision = precision_;
    nch = n_channels;
    N = frames;
    up = (mode == Resampler2::UP);
    g = std::gcd (N, (size_t) ratio);
    P = up ? (N * ratio) : (N / g);

    /* ---- copy the source loop ---- */
    source.resize (nch);
    for (uint c = 0; c < nch; c++)
      source[c].assign (src[c], src[c] + N);

    const unsigned nstages =
        (ratio == 2) ? 1u : (ratio == 4) ? 2u : 3u;

    /* stage input/output orbit lengths over the fully closed orbit */
    auto orbit_in_len = [this] (unsigned k) -> size_t {
      if (up)
        return N * (size_t (1) << k);
      else
        {
          const size_t L0 = N * ratio / g;   // source frames in the closed orbit
          return L0 / (size_t (1) << k);
        }
    };

    channels.resize (nch);
    for (uint c = 0; c < nch; c++)
      {
        ChannelCtx &ch = channels[c];
        ch.n = N;
        ch.src = source[c].data();
        ch.stages.resize (nstages);
        ch.init_states.resize (nstages);

        /* stage 0 input orbit: the source loop periodically extended to the
         * full closed-orbit length (N frames for up, N*ratio/g for down)
         */
        const size_t lin0 = orbit_in_len (0);
        std::vector<float> orbit_in (lin0);
        for (size_t i = 0; i < lin0; i++)
          orbit_in[i] = source[c][i % N];

        for (unsigned k = 0; k < nstages; k++)
          {
            // The halfband cascade reuses the same factor-2 engines, but the
            // coefficient sets are traversed in opposite orders: up runs
            // 2->4->8, down runs 8->4->2 (matching Resampler2::process_block).
            const unsigned stage_ratio = up ? (1u << (k + 1))
                                            : (ratio >> k);
            StageStream &ss = ch.stages[k];
            ss.up = up;
            ss.engine = make_iir_stage (up, stage_ratio, precision);

            const size_t Lin = orbit_in_len (k);
            if (orbit_in.size() != Lin)
              throw std::invalid_argument ("PandaResampler::PeriodicPlan: internal orbit length mismatch");

            std::vector<float> orbit_out;
            ch.init_states[k] =
                solve_periodic_state (*ss.engine, up, orbit_in, orbit_out);

            orbit_in.swap (orbit_out);
          }

        ch.reset_states();
      }
    pos = 0;
  }

  size_t
  period() const
  {
    return P;
  }

  void
  render (float * const *output, size_t frames)
  {
    if (frames == 0)
      return;
    if (!output)
      throw std::invalid_argument ("PandaResampler::PeriodicPlan::render: null output");
    const size_t last = channels[0].stages.size() - 1;
    for (size_t f = 0; f < frames; f++)
      for (uint c = 0; c < nch; c++)
        output[c][f] = channels[c].stage_output (last);
    pos += frames;
  }

  void
  seek (uint64_t frame)
  {
    /* integer modular reduction only: never route the position through double */
    const uint64_t r = frame % (uint64_t) P;
    for (uint c = 0; c < nch; c++)
      channels[c].reset_states();
    pos = 0;
    const size_t last = channels[0].stages.size() - 1;
    for (uint64_t i = 0; i < r; i++)
      for (uint c = 0; c < nch; c++)
        seek_dummy[c] = channels[c].stage_output (last);
    pos = r;
  }

  void
  reset()
  {
    for (uint c = 0; c < nch; c++)
      channels[c].reset_states();
    pos = 0;
  }
};

/* ------------------------------------------------------------------ */
/* Public facade                                                       */
/* ------------------------------------------------------------------ */

PeriodicPlan::PeriodicPlan (Resampler2::Mode mode, uint ratio,
                            Resampler2::Precision precision, uint n_channels,
                            const float * const *source, size_t frames) :
  impl_ (std::make_unique<Impl> (mode, ratio, precision, n_channels, source, frames))
{
}

PeriodicPlan::~PeriodicPlan() = default;

size_t
PeriodicPlan::period() const
{
  return impl_->period();
}

void
PeriodicPlan::render (float * const *output, size_t frames)
{
  impl_->render (output, frames);
}

void
PeriodicPlan::seek (uint64_t frame)
{
  impl_->seek (frame);
}

void
PeriodicPlan::reset()
{
  impl_->reset();
}

} // namespace PandaResampler
