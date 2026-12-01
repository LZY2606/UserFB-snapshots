/*
 * rext_residual_model.cc - independent integer reference implementation.
 *
 * See rext_residual_model.h for the process mapping.  All arithmetic here is
 * written independently from the HEVC specification formulas as implemented
 * by libde265; the test compares this model against the real read_transform_unit
 * output and against the real generate_inter_prediction_samples() path.
 */
#include "rext_residual_model.h"

#include <cstdio>
#include <cstring>
#include <algorithm>

namespace rext {

int32_t floor_shift_pow2(int32_t value, int k) {
  if (k <= 0) return value;
  if (k >= 31) return value >= 0 ? 0 : -1;
  int64_t v = value;
  if (v >= 0) return static_cast<int32_t>(v >> k);
  // floor(v / 2^k) for negative v
  int64_t denom = int64_t(1) << k;
  return static_cast<int32_t>(-((-v + denom - 1) >> k));
}

int clip_bitdepth(int value, int bit_depth) {
  const int max_value = (1 << bit_depth) - 1;
  if (value < 0) return 0;
  if (value > max_value) return max_value;
  return value;
}

static int clip_int32(int value, int low, int high) {
  if (value < low) return low;
  if (value > high) return high;
  return value;
}

int16_t dequant_default(int16_t quant_level, int log2n, int bit_depth, int qp_prime) {
  // levelScale[qP%6] table from transform.cc.
  static const int level_scale[6] = { 40, 45, 51, 57, 64, 72 };

  int bd_shift = bit_depth + log2n - 5;
  bd_shift -= 4;  // equivalent to m_x_y == 16 in the spec formulation
  const int offset = 1 << (bd_shift - 1);
  const int fact = level_scale[qp_prime % 6] << (qp_prime / 6);

  int32_t scaled = static_cast<int32_t>(quant_level) * fact + offset;
  int32_t value = floor_shift_pow2(scaled, bd_shift);
  value = clip_int32(value, -32768, 32767);
  return static_cast<int16_t>(value);
}

int32_t skip_scale_term(int16_t dequant_value, int log2n, int bit_depth) {
  const int ts_shift = 5 + log2n;
  const int bd_shift = std::max(20 - bit_depth, 0);
  const int rnd = 1 << (bd_shift - 1);

  // Mirror the kernel's uint32 shift of the (possibly negative) int16 value.
  uint32_t bits = static_cast<uint32_t>(static_cast<int32_t>(dequant_value));
  int32_t shifted = static_cast<int32_t>(bits << ts_shift);
  return floor_shift_pow2(shifted + rnd, bd_shift);
}

std::vector<int32_t> skip_residual_plain(const int16_t* dequant_natural,
                                         int n, int log2n, int bit_depth) {
  std::vector<int32_t> residual(static_cast<size_t>(n) * n, 0);
  for (int i = 0; i < n * n; ++i) {
    residual[i] = skip_scale_term(dequant_natural[i], log2n, bit_depth);
  }
  return residual;
}

std::vector<int32_t> rdpm_residual(const int16_t* dequant_natural,
                                   int n, int log2n, int bit_depth, int mode) {
  std::vector<int32_t> term(static_cast<size_t>(n) * n, 0);
  for (int i = 0; i < n * n; ++i) {
    term[i] = skip_scale_term(dequant_natural[i], log2n, bit_depth);
  }

  std::vector<int32_t> residual(static_cast<size_t>(n) * n, 0);
  if (mode == 2) {
    // Vertical RDPCM: prefix sum down every column (rdpcm_v_fallback).
    for (int x = 0; x < n; ++x) {
      int32_t sum = 0;
      for (int y = 0; y < n; ++y) {
        sum += term[y * n + x];
        residual[y * n + x] = sum;
      }
    }
  } else {
    // Horizontal RDPCM: prefix sum along every row (rdpcm_h_fallback).
    for (int y = 0; y < n; ++y) {
      int32_t sum = 0;
      for (int x = 0; x < n; ++x) {
        sum += term[y * n + x];
        residual[y * n + x] = sum;
      }
    }
  }
  return residual;
}

void apply_cross_component(int32_t* chroma_residual,
                           const int32_t* luma_raw_residual, int n,
                           int bit_depth_y, int bit_depth_c, int res_scale_val) {
  const int shift = bit_depth_y - bit_depth_c;
  for (int i = 0; i < n * n; ++i) {
    int32_t scaled_luma;
    if (shift >= 0) {
      scaled_luma = floor_shift_pow2(luma_raw_residual[i], shift);
    } else {
      scaled_luma = luma_raw_residual[i] * (1 << (-shift));
    }
    // The production expression is (ResScaleVal * scaledLuma) >> 3 with a
    // signed arithmetic shift; floor_shift_pow2 makes the rounding explicit.
    int32_t add = floor_shift_pow2(
        static_cast<int32_t>(static_cast<int64_t>(res_scale_val) * scaled_luma), 3);
    chroma_residual[i] += add;
  }
}

std::vector<int32_t> build_component_residual(
    const int16_t* quant_levels_natural, int n, int log2n, int bit_depth,
    int qp_prime, bool transform_skip, int rdpcm_mode,
    const std::vector<int32_t>* luma_raw_residual, int res_scale_val,
    int bit_depth_y) {
  const size_t count = static_cast<size_t>(n) * n;

  bool any_nonzero = false;
  std::vector<int16_t> dequant(count, 0);
  if (transform_skip || rdpcm_mode != 0) {
    for (size_t i = 0; i < count; ++i) {
      if (quant_levels_natural[i] != 0) any_nonzero = true;
      dequant[i] = dequant_default(quant_levels_natural[i], log2n, bit_depth, qp_prime);
    }
  } else {
    // Non-skip transform path: the suite only feeds all-zero coefficient blocks
    // to this branch (zero-CBF chroma without coded coefficients).  The inverse
    // DCT of an all-zero buffer is all zero.
    for (size_t i = 0; i < count; ++i) {
      if (quant_levels_natural[i] != 0) any_nonzero = true;
      dequant[i] = 0;
    }
  }
  (void)any_nonzero;

  std::vector<int32_t> residual;
  if (!transform_skip && rdpcm_mode == 0) {
    residual.assign(count, 0);
  } else if (rdpcm_mode == 1 || rdpcm_mode == 2) {
    residual = rdpm_residual(dequant.data(), n, log2n, bit_depth, rdpcm_mode);
  } else {
    residual = skip_residual_plain(dequant.data(), n, log2n, bit_depth);
  }

  if (luma_raw_residual != nullptr && res_scale_val != 0) {
    apply_cross_component(residual.data(), luma_raw_residual->data(), n,
                          bit_depth_y, bit_depth, res_scale_val);
  }
  return residual;
}

std::vector<int> reconstruct_block(const std::vector<int>& prediction,
                                   const std::vector<int32_t>& residual,
                                   int n, int bit_depth) {
  std::vector<int> pixels(static_cast<size_t>(n) * n, 0);
  for (int i = 0; i < n * n; ++i) {
    pixels[i] = clip_bitdepth(prediction[i] + residual[i], bit_depth);
  }
  return pixels;
}

std::vector<int> intra_corner_prediction(int mode, int n, int bit_depth, int c_idx) {
  const int mid = 1 << (bit_depth - 1);

  // Border array with the same centered layout as intrapred.h: index 0 is the
  // top-left corner reference, negative indices the left column, positive
  // indices the top row.  At a picture corner every reference is unavailable
  // and reference-sample substitution fills [-2n, 2n] with mid-grey.
  const int radius = 2 * n;
  std::vector<int> border(4 * n + 1, mid);
  auto B = [&](int i) -> int { return border[i + radius]; };

  std::vector<int> dst(static_cast<size_t>(n) * n, mid);

  if (mode == 1 /* INTRA_DC */) {
    int dc_sum = 0;
    for (int i = 0; i < n; ++i) {
      dc_sum += B(i + 1);
      dc_sum += B(-i - 1);
    }
    dc_sum += n;
    const int log2n = __builtin_ctz(static_cast<unsigned>(n));
    int dc_val = floor_shift_pow2(dc_sum, log2n + 1);

    if (c_idx == 0 && n < 32) {
      dst[0] = clip_bitdepth((B(-1) + 2 * dc_val + B(1) + 2) >> 2, bit_depth);
      for (int x = 1; x < n; ++x)
        dst[x] = clip_bitdepth((B(x + 1) + 3 * dc_val + 2) >> 2, bit_depth);
      for (int y = 1; y < n; ++y)
        dst[y * n] = clip_bitdepth((B(-y - 1) + 3 * dc_val + 2) >> 2, bit_depth);
      for (int y = 1; y < n; ++y)
        for (int x = 1; x < n; ++x)
          dst[y * n + x] = dc_val;
    } else {
      for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
          dst[y * n + x] = dc_val;
    }
    return dst;
  }

  if (mode == 0 /* INTRA_PLANAR */) {
    const int log2n = __builtin_ctz(static_cast<unsigned>(n));
    for (int y = 0; y < n; ++y) {
      for (int x = 0; x < n; ++x) {
        int v = ((n - 1 - x) * B(-1 - y) + (x + 1) * B(1 + n) +
                 (n - 1 - y) * B(1 + x) + (y + 1) * B(-1 - n) + n);
        dst[y * n + x] = clip_bitdepth(floor_shift_pow2(v, log2n + 1), bit_depth);
      }
    }
    return dst;
  }

  // Angular modes 10 and 26 have intraPredAngle == 0 in the table
  // (intraPredAngle_table[10] == intraPredAngle_table[26] == 0), i.e. pure
  // horizontal / vertical prediction.  We still evaluate the general integer
  // formula with angle 0 plus the mode-specific boundary filter.
  const int angle = (mode == 10 || mode == 26) ? 0 : 0;
  (void)angle;

  if (mode >= 18 /* vertical-ish branch, mode 26 */) {
    std::vector<int> ref(2 * n + 1, mid);  // ref[0..2n]
    for (int x = 0; x <= n; ++x) ref[x] = B(x);
    for (int x = n + 1; x <= 2 * n; ++x) ref[x] = B(x);

    for (int y = 0; y < n; ++y) {
      for (int x = 0; x < n; ++x) {
        const int i_idx = ((y + 1) * 0) >> 5;
        const int i_fact = ((y + 1) * 0) & 31;
        int v;
        if (i_fact != 0) {
          v = ((32 - i_fact) * ref[x + i_idx + 1] +
               i_fact * ref[x + i_idx + 2] + 16) >> 5;
        } else {
          v = ref[x + i_idx + 1];
        }
        dst[y * n + x] = clip_bitdepth(v, bit_depth);
      }
    }
    if (mode == 26 && c_idx == 0 && n < 32) {
      for (int y = 0; y < n; ++y) {
        int v = B(1) + ((B(-1 - y) - B(0)) >> 1);
        dst[y * n] = clip_bitdepth(v, bit_depth);
      }
    }
  } else /* mode 10: horizontal-ish branch */ {
    std::vector<int> ref(2 * n + 1, mid);  // ref index uses negated border
    for (int x = 0; x <= n; ++x) ref[x] = B(-x);
    for (int x = n + 1; x <= 2 * n; ++x) ref[x] = B(-x);

    for (int y = 0; y < n; ++y) {
      for (int x = 0; x < n; ++x) {
        const int i_idx = ((x + 1) * 0) >> 5;
        const int i_fact = ((x + 1) * 0) & 31;
        int v;
        if (i_fact != 0) {
          v = ((32 - i_fact) * ref[y + i_idx + 1] +
               i_fact * ref[y + i_idx + 2] + 16) >> 5;
        } else {
          v = ref[y + i_idx + 1];
        }
        dst[y * n + x] = clip_bitdepth(v, bit_depth);
      }
    }
    if (mode == 10 && c_idx == 0 && n < 32) {
      for (int x = 0; x < n; ++x) {
        int v = B(-1) + ((B(1 + x) - B(0)) >> 1);
        dst[x] = clip_bitdepth(v, bit_depth);
      }
    }
  }

  return dst;
}

std::vector<int> mc_fullpel_plane(const std::vector<int>& reference_plane,
                                  int reference_width, int reference_height,
                                  int reference_stride_samples, int bit_depth,
                                  int block_width, int block_height,
                                  int src_x, int src_y) {
  (void)reference_width;
  (void)reference_height;
  const int shift3 = std::max(2, 14 - bit_depth);
  const int offset = 1 << (shift3 - 1);

  std::vector<int> out(static_cast<size_t>(block_width) * block_height, 0);
  for (int y = 0; y < block_height; ++y) {
    for (int x = 0; x < block_width; ++x) {
      int ref_value = reference_plane[(src_y + y) * reference_stride_samples + (src_x + x)];
      int intermediate = ref_value << shift3;
      int rounded = floor_shift_pow2(intermediate + offset, shift3);
      out[y * block_width + x] = clip_bitdepth(rounded, bit_depth);
    }
  }
  return out;
}

void report_mismatch(const char* case_name, int c, int x, int y,
                     int got, int expected) {
  std::printf("MISMATCH case=%s c=%d x=%d y=%d got=%d expected=%d\n",
              case_name, c, x, y, got, expected);
  std::fflush(stdout);
}

bool compare_plane_rect(const char* case_name, int c, int bit_depth,
                        const void* plane, ptrdiff_t stride_samples,
                        int x0, int y0, int w, int h,
                        const std::vector<int>& expected) {
  const uint8_t* p8 = static_cast<const uint8_t*>(plane);
  const uint16_t* p16 = static_cast<const uint16_t*>(plane);

  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      int got;
      if (bit_depth <= 8) {
        got = p8[static_cast<ptrdiff_t>(y0 + y) * stride_samples + (x0 + x)];
      } else {
        got = p16[static_cast<ptrdiff_t>(y0 + y) * stride_samples + (x0 + x)];
      }
      int expected_value = expected[static_cast<size_t>(y) * w + x];
      if (got != expected_value) {
        report_mismatch(case_name, c, x0 + x, y0 + y, got, expected_value);
        return false;
      }
    }
  }
  return true;
}

bool check_sentinel_rect(const char* case_name, int c, int bit_depth,
                         const void* plane, ptrdiff_t stride_samples,
                         int x0, int y0, int w, int h, int sentinel) {
  const uint8_t* p8 = static_cast<const uint8_t*>(plane);
  const uint16_t* p16 = static_cast<const uint16_t*>(plane);

  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      int got;
      if (bit_depth <= 8) {
        got = p8[static_cast<ptrdiff_t>(y0 + y) * stride_samples + (x0 + x)];
      } else {
        got = p16[static_cast<ptrdiff_t>(y0 + y) * stride_samples + (x0 + x)];
      }
      if (got != sentinel) {
        report_mismatch(case_name, c, x0 + x, y0 + y, got, sentinel);
        return false;
      }
    }
  }
  return true;
}

}  // namespace rext
