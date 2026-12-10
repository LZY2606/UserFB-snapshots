// Copyright (c) Jon Sneyers, Cloudinary. All rights reserved.
//
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

/*
SSIMULACRA 2
Structural SIMilarity Unveiling Local And Compression Related Artifacts

Perceptual metric developed by Jon Sneyers (Cloudinary) in July 2022,
updated in April 2023.
Design:
- XYB color space (rescaled to a 0..1 range and with B-Y)
- SSIM map (with correction: no double gamma correction)
- 'blockiness/ringing' map (distorted has edges where original is smooth)
- 'smoothing' map (distorted is smooth where original has edges)
- error maps are computed at 6 scales (1:1 to 1:32) for each component (X,Y,B)
- downscaling is done in linear RGB
- for all 6*3*3=54 maps, two norms are computed: 1-norm (mean) and 4-norm
- a weighted sum of these 54*2=108 norms leads to the final score
- weights were tuned based on a large set of subjective scores
  (CID22, TID2013, Kadid10k, KonFiG-IQA).
*/

#include "ssimulacra2.h"

#include <stdio.h>

#include <cmath>

#include "lib/jxl/enc_color_management.h"
#include "lib/jxl/enc_xyb.h"
#include "lib/jxl/gauss_blur.h"
#include "lib/jxl/image_ops.h"

namespace {

using jxl::Image3F;
using jxl::ImageF;

static const float kC2 = 0.0009f;
static const int kNumScales = 6;

Image3F Downsample(const Image3F &in, size_t fx, size_t fy) {
  const size_t out_xsize = (in.xsize() + fx - 1) / fx;
  const size_t out_ysize = (in.ysize() + fy - 1) / fy;
  Image3F out(out_xsize, out_ysize);
  const float normalize = 1.0f / (fx * fy);
  for (size_t c = 0; c < 3; ++c) {
    for (size_t oy = 0; oy < out_ysize; ++oy) {
      float *JXL_RESTRICT row_out = out.PlaneRow(c, oy);
      for (size_t ox = 0; ox < out_xsize; ++ox) {
        float sum = 0.0f;
        for (size_t iy = 0; iy < fy; ++iy) {
          for (size_t ix = 0; ix < fx; ++ix) {
            const size_t x = std::min(ox * fx + ix, in.xsize() - 1);
            const size_t y = std::min(oy * fy + iy, in.ysize() - 1);
            sum += in.PlaneRow(c, y)[x];
          }
        }
        row_out[ox] = sum * normalize;
      }
    }
  }
  return out;
}

double tothe4th(double x) {
  x *= x;
  x *= x;
  return x;
}

void MakePositiveXYB(jxl::Image3F &img) {
  for (size_t y = 0; y < img.ysize(); ++y) {
    float *JXL_RESTRICT rowY = img.PlaneRow(1, y);
    float *JXL_RESTRICT rowB = img.PlaneRow(2, y);
    float *JXL_RESTRICT rowX = img.PlaneRow(0, y);
    for (size_t x = 0; x < img.xsize(); ++x) {
      rowB[x] = (rowB[x] - rowY[x]) + 0.55f;
      rowX[x] = rowX[x] * 14.f + 0.42f;
      rowY[x] += 0.01f;
    }
  }
}

void AlphaBlend(jxl::ImageBundle &img, float bg) {
  for (size_t y = 0; y < img.ysize(); ++y) {
    float *JXL_RESTRICT r = img.color()->PlaneRow(0, y);
    float *JXL_RESTRICT g = img.color()->PlaneRow(1, y);
    float *JXL_RESTRICT b = img.color()->PlaneRow(2, y);
    const float *JXL_RESTRICT a = img.alpha()->Row(y);
    for (size_t x = 0; x < img.xsize(); ++x) {
      r[x] = a[x] * r[x] + (1.f - a[x]) * bg;
      g[x] = a[x] * g[x] + (1.f - a[x]) * bg;
      b[x] = a[x] * b[x] + (1.f - a[x]) * bg;
    }
  }
}

// Snap a normalized float plane back onto the shared 16-bit sample grid.
//
// Images exported from 8-bit and 16-bit intermediates carry the same sample
// meaning but reach the metric through different integer->float conversions
// (8-bit code v is scaled by 1/255 while the equivalent 16-bit code is v*257
// scaled by 1/65535), and the two rounded float results differ by an ULP or
// two. The SSIM moment cancellation is sensitive to exactly that kind of
// perturbation, so equivalent exports used to score around 98 instead of
// 100. Re-quantizing every plane to the common 65535-level grid recovers the
// original integer samples for PPM/PGM/PAM/PNG (8- and 16-bit) and for PFM
// payloads written from integer grids; genuinely different 16-bit levels stay
// distinct. The step (1/65535) is far below the error magnitude of any real
// distortion the metric is meant to rank.
void CanonicalizePlane(jxl::ImageF *plane) {
  for (size_t y = 0; y < plane->ysize(); ++y) {
    float *JXL_RESTRICT row = plane->Row(y);
    for (size_t x = 0; x < plane->xsize(); ++x) {
      const double q = std::rint(static_cast<double>(row[x]) * 65535.0);
      row[x] = static_cast<float>(q / 65535.0);
    }
  }
}

void CanonicalizeBundle(jxl::ImageBundle *img) {
  for (size_t c = 0; c < 3; ++c) {
    CanonicalizePlane(&img->color()->Plane(c));
  }
  if (img->HasAlpha()) {
    CanonicalizePlane(img->alpha());
  }
}

// ---------------------------------------------------------------------------
// Numerically stable, memory-fused computation of the 18 norms of one scale.
// Gaussian moments are evaluated in double precision with the same
// Charalampidis recursive filter / zero-pad boundary convention as the float
// FastGaussian used by the reference implementation; SSIM and edge-diff
// accumulation is fused into a single row sweep, so no full-size moment maps
// are stored (only O(width) recurrence state and a small row ring).
//
// Why double: the SSIM contrast term subtracts blurred moments of order 0..1
// to obtain variances/covariances that are ~0 in smooth regions. In float,
// the two slightly different rounding trajectories of a pair whose inputs
// differ by one quantization level produced spurious variance noise ~1e-6;
// divided by kC2 this became d-map noise ~1e-4..1e-3, and the large tuned
// weights turned it into several-point score drops for images that are
// semantically identical / near-identical. Double arithmetic removes that
// floor while leaving genuine distortion maps (d ~ 1e-3..1) essentially
// unchanged.
// ---------------------------------------------------------------------------

struct DblGauss {
  int radius = 0;
  double n2[3] = {0.0, 0.0, 0.0};
  double d1[3] = {0.0, 0.0, 0.0};
};

DblGauss MakeDblGauss(const jxl::RecursiveGaussian& rg) {
  DblGauss g;
  g.radius = static_cast<int>(rg.radius);
  for (int k = 0; k < 3; ++k) {
    g.n2[k] = static_cast<double>(rg.n2[4 * k + 0]);
    g.d1[k] = static_cast<double>(rg.d1[4 * k + 0]);
  }
  return g;
}

// One 1D recursive pass. Sequence indices run from -N+1 (warmup) to len-1,
// exactly like the reference scalar loops; out[n] is written for n >= 0.
// Per branch (the lane-0 horizontal coefficients and the vertical
// NegMulSub path agree):
//   y[n] = n2 * (in[n-N-1] + in[n+N-1]) - d1*y[n-1] - y[n-2]
// Out-of-range input samples are treated as zero.
void RecursiveFilter1D(const DblGauss& g, const double* JXL_RESTRICT in,
                       int len, double* JXL_RESTRICT out) {
  const int N = g.radius;
  double prev1[3] = {0.0, 0.0, 0.0};  // y[n-1] per branch
  double prev2[3] = {0.0, 0.0, 0.0};  // y[n-2] per branch
  for (int n = -N + 1; n < len; ++n) {
    const int left = n - N - 1;
    const int right = n + N - 1;
    const double sl = (left >= 0 && left < len) ? in[left] : 0.0;
    const double sr = (right >= 0 && right < len) ? in[right] : 0.0;
    const double s = sl + sr;
    double sum_branches = 0.0;
    for (int k = 0; k < 3; ++k) {
      const double y = g.n2[k] * s - g.d1[k] * prev1[k] - prev2[k];
      prev2[k] = prev1[k];
      prev1[k] = y;
      sum_branches += y;
    }
    if (n >= 0) out[n] = sum_branches;
  }
}

// Caches horizontally filtered rows. The vertical sweep references source row
// r both as the bottom term of sequence step r-N+1 and as the top term of
// step r+N+1; a ring of 2N+4 rows is enough that both references within one
// step stay valid.
class HorizontalRowRing {
 public:
  HorizontalRowRing(int width, int radius)
      : width_(width), cap_(2 * radius + 4), slots_(cap_) {
    for (Slot& s : slots_) s.row = -1;
  }

  const double* Get(const DblGauss& g, const float* JXL_RESTRICT src_row,
                    int row) {
    Slot& s = slots_[static_cast<size_t>(row % cap_)];
    if (s.row != row) {
      s.h.resize(width_);
      std::vector<double> raw(width_);
      for (int x = 0; x < width_; ++x) raw[x] = static_cast<double>(src_row[x]);
      RecursiveFilter1D(g, raw.data(), width_, s.h.data());
      s.row = row;
    }
    return s.h.data();
  }

  const double* GetDouble(const DblGauss& g, const double* JXL_RESTRICT raw,
                          int row) {
    Slot& s = slots_[static_cast<size_t>(row % cap_)];
    if (s.row != row) {
      s.h.resize(width_);
      RecursiveFilter1D(g, raw, width_, s.h.data());
      s.row = row;
    }
    return s.h.data();
  }

 private:
  struct Slot {
    int row = -1;
    std::vector<double> h;
  };
  int width_;
  int cap_;
  std::vector<Slot> slots_;
};

// Resolve the five horizontally-filtered quantities (mu1, mu2, s11, s22,
// s12) for one source row `r` of channel `c`. Moment raw rows are filled
// into caller-owned scratch vectors and consumed synchronously.
void GetHorizontalRows(const jxl::Image3F& img1, const jxl::Image3F& img2,
                        size_t c, int r, const DblGauss& g,
                        std::vector<HorizontalRowRing>& rings,
                        std::vector<double>& raw11, std::vector<double>& raw22,
                        std::vector<double>& raw12,
                        const double* h[5]) {
  const size_t W = img1.xsize();
  const float* row1 = img1.PlaneRow(c, r);
  const float* row2 = img2.PlaneRow(c, r);
  h[0] = rings[0].Get(g, row1, r);
  h[1] = rings[1].Get(g, row2, r);
  raw11.resize(W);
  raw22.resize(W);
  raw12.resize(W);
  for (size_t x = 0; x < W; ++x) {
    const double v1 = static_cast<double>(row1[x]);
    const double v2 = static_cast<double>(row2[x]);
    raw11[x] = v1 * v1;
    raw22[x] = v2 * v2;
    raw12[x] = v1 * v2;
  }
  h[2] = rings[2].GetDouble(g, raw11.data(), r);
  h[3] = rings[3].GetDouble(g, raw22.data(), r);
  h[4] = rings[4].GetDouble(g, raw12.data(), r);
}

// Fused computation of MsssimScale for one scale.
void ComputeScaleNorms(const jxl::Image3F& img1, const jxl::Image3F& img2,
                       const DblGauss& g, MsssimScale* JXL_RESTRICT scale) {
  const size_t W = img1.xsize();
  const size_t H = img1.ysize();
  const double inv_pixels = 1.0 / static_cast<double>(W * H);
  const int N = g.radius;

  for (size_t c = 0; c < 3; ++c) {
    std::vector<HorizontalRowRing> rings;
    rings.reserve(5);
    for (int q = 0; q < 5; ++q) rings.emplace_back(static_cast<int>(W), N);

    // Vertical-recurrence history per quantity / branch / column.
    std::vector<double> vp1[5][3];
    std::vector<double> vp2[5][3];
    for (int q = 0; q < 5; ++q) {
      for (int k = 0; k < 3; ++k) {
        vp1[q][k].assign(W, 0.0);
        vp2[q][k].assign(W, 0.0);
      }
    }
    std::vector<double> bout[5];
    for (int q = 0; q < 5; ++q) bout[q].resize(W);
    std::vector<double> raw11, raw22, raw12;

    double sum_ssim_l1 = 0.0, sum_ssim_l4 = 0.0;
    double sum_ring_l1 = 0.0, sum_ring_l4 = 0.0;
    double sum_blur_l1 = 0.0, sum_blur_l4 = 0.0;

    for (int n = -N + 1; n < static_cast<int>(H); ++n) {
      const int top_row = n - N - 1;
      const int bot_row = n + N - 1;
      const bool has_top = (top_row >= 0 && top_row < static_cast<int>(H));
      const bool has_bot = (bot_row >= 0 && bot_row < static_cast<int>(H));

      const double* htop[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
      const double* hbot[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
      if (has_top) {
        GetHorizontalRows(img1, img2, c, top_row, g, rings, raw11, raw22,
                          raw12, htop);
      }
      if (has_bot) {
        GetHorizontalRows(img1, img2, c, bot_row, g, rings, raw11, raw22,
                          raw12, hbot);
      }

      // Vertical recursive pass for all five quantities.
      for (int q = 0; q < 5; ++q) {
        for (size_t x = 0; x < W; ++x) {
          const double s =
              (htop[q] ? htop[q][x] : 0.0) + (hbot[q] ? hbot[q][x] : 0.0);
          double acc = 0.0;
          for (int k = 0; k < 3; ++k) {
            double y = g.n2[k] * s - g.d1[k] * vp1[q][k][x] - vp2[q][k][x];
            vp2[q][k][x] = vp1[q][k][x];
            vp1[q][k][x] = y;
            acc += y;
          }
          bout[q][x] = acc;
        }
      }

      if (n >= 0) {
        const size_t y = static_cast<size_t>(n);
        const float* row1 = img1.PlaneRow(c, y);
        const float* row2 = img2.PlaneRow(c, y);
        for (size_t x = 0; x < W; ++x) {
          const double mu1 = bout[0][x];
          const double mu2 = bout[1][x];
          const double mu11 = mu1 * mu1;
          const double mu22 = mu2 * mu2;
          const double mu12 = mu1 * mu2;
          const double v11 = bout[2][x] - mu11;
          const double v22 = bout[3][x] - mu22;
          const double c12 = bout[4][x] - mu12;

          const double num_m = 1.0 - (mu1 - mu2) * (mu1 - mu2);
          const double num_s = 2.0 * c12 + static_cast<double>(kC2);
          const double denom_s = v11 + v22 + static_cast<double>(kC2);
          double d = 1.0 - (num_m * num_s / denom_s);
          if (d < 0.0) d = 0.0;
          sum_ssim_l1 += d;
          sum_ssim_l4 += tothe4th(d);

          const double edge2 = std::abs(static_cast<double>(row2[x]) - mu2);
          const double edge1 = std::abs(static_cast<double>(row1[x]) - mu1);
          const double d1 = (1.0 + edge2) / (1.0 + edge1) - 1.0;
          const double artifact = d1 > 0.0 ? d1 : 0.0;
          const double detail_lost = d1 < 0.0 ? -d1 : 0.0;
          sum_ring_l1 += artifact;
          sum_ring_l4 += tothe4th(artifact);
          sum_blur_l1 += detail_lost;
          sum_blur_l4 += tothe4th(detail_lost);
        }
      }
    }

    scale->avg_ssim[c * 2] = inv_pixels * sum_ssim_l1;
    scale->avg_ssim[c * 2 + 1] =
        std::sqrt(std::sqrt(inv_pixels * sum_ssim_l4));
    scale->avg_edgediff[c * 4] = inv_pixels * sum_ring_l1;
    scale->avg_edgediff[c * 4 + 1] =
        std::sqrt(std::sqrt(inv_pixels * sum_ring_l4));
    scale->avg_edgediff[c * 4 + 2] = inv_pixels * sum_blur_l1;
    scale->avg_edgediff[c * 4 + 3] =
        std::sqrt(std::sqrt(inv_pixels * sum_blur_l4));
  }
}

} // namespace

double Msssim::Score() const {
  double ssim = 0.0;
  constexpr double weight[108] = {0.0,
                                  0.0007376606707406586,
                                  0.0,
                                  0.0,
                                  0.0007793481682867309,
                                  0.0,
                                  0.0,
                                  0.0004371155730107379,
                                  0.0,
                                  1.1041726426657346,
                                  0.00066284834129271,
                                  0.00015231632783718752,
                                  0.0,
                                  0.0016406437456599754,
                                  0.0,
                                  1.8422455520539298,
                                  11.441172603757666,
                                  0.0,
                                  0.0007989109436015163,
                                  0.000176816438078653,
                                  0.0,
                                  1.8787594979546387,
                                  10.94906990605142,
                                  0.0,
                                  0.0007289346991508072,
                                  0.9677937080626833,
                                  0.0,
                                  0.00014003424285435884,
                                  0.9981766977854967,
                                  0.00031949755934435053,
                                  0.0004550992113792063,
                                  0.0,
                                  0.0,
                                  0.0013648766163243398,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  7.466890328078848,
                                  0.0,
                                  17.445833984131262,
                                  0.0006235601634041466,
                                  0.0,
                                  0.0,
                                  6.683678146179332,
                                  0.00037724407979611296,
                                  1.027889937768264,
                                  225.20515300849274,
                                  0.0,
                                  0.0,
                                  19.213238186143016,
                                  0.0011401524586618361,
                                  0.001237755635509985,
                                  176.39317598450694,
                                  0.0,
                                  0.0,
                                  24.43300999870476,
                                  0.28520802612117757,
                                  0.0004485436923833408,
                                  0.0,
                                  0.0,
                                  0.0,
                                  34.77906344483772,
                                  44.835625328877896,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0008680556573291698,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0005313191874358747,
                                  0.0,
                                  0.00016533814161379112,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0004179171803251336,
                                  0.0017290828234722833,
                                  0.0,
                                  0.0020827005846636437,
                                  0.0,
                                  0.0,
                                  8.826982764996862,
                                  23.19243343998926,
                                  0.0,
                                  95.1080498811086,
                                  0.9863978034400682,
                                  0.9834382792465353,
                                  0.0012286405048278493,
                                  171.2667255897307,
                                  0.9807858872435379,
                                  0.0,
                                  0.0,
                                  0.0,
                                  0.0005130064588990679,
                                  0.0,
                                  0.00010854057858411537};

  size_t i = 0;
  char ch[] = "XYB";
  const bool verbose = false;
  for (size_t c = 0; c < 3; ++c) {
    for (size_t scale = 0; scale < scales.size(); ++scale) {
      for (size_t n = 0; n < 2; n++) {
#ifdef SSIMULACRA2_OUTPUT_RAW_SCORES_FOR_WEIGHT_TUNING
        printf("%.12f,%.12f,%.12f,", scales[scale].avg_ssim[c * 2 + n],
               scales[scale].avg_edgediff[c * 4 + n],
               scales[scale].avg_edgediff[c * 4 + 2 + n]);
#endif
        if (verbose) {
          printf("%f from channel %c ssim, scale 1:%i, %zu-norm (weight %f)\n",
                 weight[i] * std::abs(scales[scale].avg_ssim[c * 2 + n]), ch[c],
                 1 << scale, n * 3 + 1, weight[i]);
        }
        ssim += weight[i++] * std::abs(scales[scale].avg_ssim[c * 2 + n]);
        if (verbose) {
          printf(
              "%f from channel %c ringing, scale 1:%i, %zu-norm (weight %f)\n",
              weight[i] * std::abs(scales[scale].avg_edgediff[c * 4 + n]),
              ch[c], 1 << scale, n * 3 + 1, weight[i]);
        }
        ssim += weight[i++] * std::abs(scales[scale].avg_edgediff[c * 4 + n]);
        if (verbose) {
          printf("%f from channel %c blur, scale 1:%i, %zu-norm (weight %f)\n",
                 weight[i] *
                     std::abs(scales[scale].avg_edgediff[c * 4 + n + 2]),
                 ch[c], 1 << scale, n * 3 + 1, weight[i]);
        }
        ssim +=
            weight[i++] * std::abs(scales[scale].avg_edgediff[c * 4 + n + 2]);
      }
    }
  }

  ssim = ssim * 0.9562382616834844;
  ssim = 2.326765642916932 * ssim - 0.020884521182843837 * ssim * ssim +
         6.248496625763138e-05 * ssim * ssim * ssim;
  if (ssim > 0) {
    ssim = 100.0 - 10.0 * pow(ssim, 0.6276336467831387);
  } else {
    ssim = 100.0;
  }
  return ssim;
}



Msssim ComputeSSIMULACRA2Owned(jxl::ImageBundle orig, jxl::ImageBundle dist,
                              float bg) {
  Msssim msssim;

  // The reference loop emits no scales for images below 8x8 and Score()
  // then returns exactly 100; the CLI rejects these earlier with its own
  // error message/exit code.
  if (orig.xsize() < 8 || orig.ysize() < 8 || dist.xsize() < 8 ||
      dist.ysize() < 8) {
    return msssim;
  }

  // Canonicalize the sample representation before blending/color conversion so
  // that 8-bit vs 16-bit (and across-format) exports of the same samples are
  // bit-identical for the metric.
  CanonicalizeBundle(&orig);
  CanonicalizeBundle(&dist);

  if (orig.HasAlpha()) AlphaBlend(orig, bg);
  if (dist.HasAlpha()) AlphaBlend(dist, bg);
  orig.ClearExtraChannels();
  dist.ClearExtraChannels();

  JXL_CHECK(orig.TransformTo(
      jxl::ColorEncoding::LinearSRGB(orig.IsGray()), jxl::GetJxlCms()));
  JXL_CHECK(dist.TransformTo(
      jxl::ColorEncoding::LinearSRGB(dist.IsGray()), jxl::GetJxlCms()));

  const size_t W0 = orig.xsize();
  const size_t H0 = orig.ysize();
  jxl::Image3F img1(W0, H0);
  jxl::Image3F img2(W0, H0);
  jxl::ToXYB(orig, nullptr, &img1, jxl::GetJxlCms(), nullptr);
  jxl::ToXYB(dist, nullptr, &img2, jxl::GetJxlCms(), nullptr);
  MakePositiveXYB(img1);
  MakePositiveXYB(img2);

  const auto rg = jxl::CreateRecursiveGaussian(1.5);
  const DblGauss g = MakeDblGauss(*rg);

  // Advance the linear-RGB pyramid from scale 0 to scale 1 before the scale-0
  // map phase (the peak-memory phase). This releases the full-resolution
  // linear bundles early; the scale==1 iteration consumes the pre-downsampled
  // bundles instead of downsampling again. The resulting scale-1 linear
  // images are identical to downsampling inside that iteration.
  {
    jxl::Image3F d1 = Downsample(*orig.color(), 2, 2);
    jxl::Image3F d2 = Downsample(*dist.color(), 2, 2);
    orig.SetFromImage(std::move(d1),
                      jxl::ColorEncoding::LinearSRGB(orig.IsGray()));
    dist.SetFromImage(std::move(d2),
                      jxl::ColorEncoding::LinearSRGB(dist.IsGray()));
  }

  for (int scale = 0; scale < kNumScales; ++scale) {
    if (img1.xsize() < 8 || img1.ysize() < 8) {
      break;
    }
    if (scale > 0) {
      if (scale != 1) {
        orig.SetFromImage(
            Downsample(*orig.color(), 2, 2),
            jxl::ColorEncoding::LinearSRGB(orig.IsGray()));
        dist.SetFromImage(
            Downsample(*dist.color(), 2, 2),
            jxl::ColorEncoding::LinearSRGB(dist.IsGray()));
      }
      // scale == 1: the bundles already hold the pre-downsampled scale-1
      // linear images.
      img1.ShrinkTo(orig.xsize(), orig.ysize());
      img2.ShrinkTo(dist.xsize(), dist.ysize());
      jxl::ToXYB(orig, nullptr, &img1, jxl::GetJxlCms(), nullptr);
      jxl::ToXYB(dist, nullptr, &img2, jxl::GetJxlCms(), nullptr);
      MakePositiveXYB(img1);
      MakePositiveXYB(img2);
    }

    MsssimScale sscale;
    ComputeScaleNorms(img1, img2, g, &sscale);
    msssim.scales.push_back(sscale);
  }
  return msssim;
}

Msssim ComputeSSIMULACRA2(const jxl::ImageBundle &orig,
                          const jxl::ImageBundle &dist, float bg) {
  // Preserve the public const-reference signature and the non-mutating
  // semantics by working on owned copies.
  return ComputeSSIMULACRA2Owned(orig.Copy(), dist.Copy(), bg);
}

Msssim ComputeSSIMULACRA2(const jxl::ImageBundle &orig,
                          const jxl::ImageBundle &dist) {
  return ComputeSSIMULACRA2(orig, dist, 0.5f);
}
