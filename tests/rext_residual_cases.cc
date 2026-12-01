/*
 * rext_residual_cases.cc - C++17 regression for the interaction of RExt
 * cross-component residual prediction and RDPCM in libde265.
 *
 * Every case builds a REAL seq_parameter_set / pic_parameter_set (via the
 * library's own defaults + derived values and default scaling matrices), a
 * REAL de265_image and thread_context, and hand-plans the CABAC syntax.  The
 * arithmetic bins are emitted with the library's CABAC_encoder_bitstream and
 * a parallel context_model_table initialised identically to the decoder's
 * table; the bytes are then fed to the real CABAC_decoder and the real
 * read_transform_unit(), consecutively for adjacent TUs.  No production
 * decoder/encoder is used to derive expected coefficients or references:
 * those come from tests/rext_residual_model.cc.
 *
 * This file has no main(): task_support/driver.c provides it and registers
 * the task_cases[] table below into the syntax / residual / reference groups.
 */
#include "task_support/check.h"
#include "rext_residual_model.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

#include "libde265/de265.h"
#include "libde265/sps.h"
#include "libde265/pps.h"
#include "libde265/image.h"
#include "libde265/decctx.h"
#include "libde265/slice.h"
#include "libde265/cabac.h"
#include "libde265/contextmodel.h"
#include "libde265/motion.h"

/* read_transform_unit() is defined in slice.cc but not declared in a header. */
int read_transform_unit(thread_context* tctx,
                        int x0, int y0, int xBase, int yBase,
                        int xCUBase, int yCUBase,
                        int log2TrafoSize, int trafoDepth, int blkIdx,
                        int cbf_luma, int cbf_cb, int cbf_cr);

namespace {

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

std::vector<uint8_t> remove_emulation_prevention(const uint8_t* data, size_t n) {
  std::vector<uint8_t> out;
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    if (i + 2 < n && data[i] == 0x00 && data[i + 1] == 0x00 && data[i + 2] == 0x03) {
      out.push_back(0x00);
      out.push_back(0x00);
      i += 2;  /* skip the escape byte 0x03 */
    } else {
      out.push_back(data[i]);
    }
  }
  return out;
}

int signed_scale_value(int log2_abs_plus1, int sign_flag) {
  if (log2_abs_plus1 == 0) return 0;
  int magnitude = 1 << (log2_abs_plus1 - 1);
  return sign_flag ? -magnitude : magnitude;
}

std::vector<int> read_plane_rect(de265_image& img, int c,
                                 int x0, int y0, int w, int h) {
  const int bd = img.get_bit_depth(c);
  const ptrdiff_t stride = img.get_image_stride(c);
  std::vector<int> values(static_cast<size_t>(w) * h, 0);
  if (bd <= 8) {
    const uint8_t* p = img.get_image_plane(c);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        values[static_cast<size_t>(y) * w + x] =
            p[static_cast<ptrdiff_t>(y0 + y) * stride + (x0 + x)];
  } else {
    const uint16_t* p = reinterpret_cast<const uint16_t*>(img.get_image_plane(c));
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        values[static_cast<size_t>(y) * w + x] =
            p[static_cast<ptrdiff_t>(y0 + y) * stride + (x0 + x)];
  }
  return values;
}

void fill_plane_constant(de265_image& img, int c, int value) {
  const int bd = img.get_bit_depth(c);
  const int W = img.get_width(c);
  const int H = img.get_height(c);
  const ptrdiff_t stride = img.get_image_stride(c);
  if (bd <= 8) {
    uint8_t* p = img.get_image_plane(c);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x)
        p[static_cast<ptrdiff_t>(y) * stride + x] = static_cast<uint8_t>(value);
  } else {
    uint16_t* p = reinterpret_cast<uint16_t*>(img.get_image_plane(c));
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x)
        p[static_cast<ptrdiff_t>(y) * stride + x] = static_cast<uint16_t>(value);
  }
}

/* Deterministic in-range pattern so motion compensation reads varied samples. */
void write_reference_pattern(de265_image& img, int bd, int W, int H) {
  for (int c = 0; c < 3; ++c) {
    const ptrdiff_t stride = img.get_image_stride(c);
    if (bd <= 8) {
      uint8_t* p = img.get_image_plane(c);
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
          p[static_cast<ptrdiff_t>(y) * stride + x] =
              static_cast<uint8_t>((x * 37 + y * 53 + c * 97 + 11) & 0xFF);
    } else {
      uint16_t* p = reinterpret_cast<uint16_t*>(img.get_image_plane(c));
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
          p[static_cast<ptrdiff_t>(y) * stride + x] =
              static_cast<uint16_t>((x * 131 + y * 211 + c * 373 + 17) & 0x3FF);
    }
  }
}

/* ------------------------------------------------------------------ */
/* Hand-written CABAC field plan                                       */
/* ------------------------------------------------------------------ */

struct TuSpec {
  int x = 0, y = 0;          /* TU top-left in picture coordinates (444) */
  int n = 8;                 /* TU edge in samples (4 or 8) */
  int log2n = 3;

  bool inter = true;         /* CU prediction mode metadata */
  int intra_mode = 0;        /* luma intra mode when !inter (10 or 26) */

  bool code_qp_delta = false;/* emit cu_qp_delta_abs==0 in this call */
  bool cross_active = false; /* cross-component scale syntax is present */

  int cbf[3] = {1, 1, 1};
  int skip[3] = {1, 1, 1};   /* transform_skip_flag per component */
  int rdpcm_dir[3] = {-1, -1, -1}; /* -1: no explicit RDPCM; 0: H; 1: V */

  /* Cross scale plan per chroma component cIdx 1 (Cb) and 2 (Cr):
   * scale_log = log2_res_scale_abs_plus1 (0..4), scale_sign = sign bit. */
  int scale_log[3] = {0, 0, 0};
  int scale_sign[3] = {0, 0, 0};

  /* Signed quantized DC level placed at natural raster position (0,0).
   * The minimal plans use exactly one coefficient (the seeded last
   * significant coefficient at scan position 0). */
  int dc_level[3] = {1, 1, 1};

  int resolved_scale(int c) const {
    return signed_scale_value(scale_log[c], scale_sign[c]);
  }
};

/* Emits the exact bin sequence that residual_coding() / read_cross_comp_pred()
 * consume for the sparse plans used by this suite.  Context indices are the
 * ones selected by the production decoder's own formulas (the enum offsets and
 * the last-prefix / greater-1 context derivation are replicated here). */
class CabacPlanWriter {
public:
  explicit CabacPlanWriter(CABAC_encoder_bitstream& enc) : enc_(enc) {}

  void cab(int model_index, int bit) { enc_.write_CABAC_bit(model_index, bit); }
  void bypass(int bit) { enc_.write_CABAC_bypass(bit); }

  void qp_delta_abs_zero() {
    cab(CONTEXT_MODEL_CU_QP_DELTA_ABS + 0, 0);
  }

  void transform_skip_flag(int c_idx, int value) {
    cab(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + (c_idx == 0 ? 0 : 1), value);
  }

  void explicit_rdpcm_flag(int c_idx, int value) {
    cab(CONTEXT_MODEL_RDPCM_FLAG + (c_idx ? 1 : 0), value);
  }

  void explicit_rdpcm_dir(int c_idx, int value) {
    cab(CONTEXT_MODEL_RDPCM_DIR + (c_idx ? 1 : 0), value);
  }

  /* Encode last_significant_coeff_x/y_prefix for the value 0 used by all
   * plans (last coefficient at the DC position).  The context offset/shift
   * formulas mirror decode_last_significant_coeff_prefix(). */
  void last_prefix_zero(int c_idx, int log2n, bool is_y) {
    const int base = is_y ? CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX
                          : CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX;
    int ctx_offset, ctx_shift;
    if (c_idx == 0) {
      ctx_offset = 3 * (log2n - 2) + ((log2n - 1) >> 2);
      ctx_shift = (log2n + 1) >> 2;
    } else {
      ctx_offset = 15;
      ctx_shift = log2n - 2;
    }
    (void)ctx_shift;  /* value 0 uses binIdx 0 -> ctxIdxInc 0 */
    cab(base + ctx_offset + 0, 0);
  }

  void cross_scale_abs(int c_idx_minus1, int value) {
    const int base = CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 4 * c_idx_minus1;
    for (int i = 0; i < value; ++i) cab(base + i, 1);
    if (value < 4) cab(base + value, 0);
  }

  void cross_scale_sign(int c_idx_minus1, int sign_bit) {
    cab(CONTEXT_MODEL_RES_SCALE_SIGN_FLAG + c_idx_minus1, sign_bit);
  }

  /* Single DC coefficient syntax for a block whose last significant position
   * is scan index 0: the decoder seeds that coefficient, so no significant
   * coefficient flags are coded.  Binarisation used:
   *   coeff_abs_level_greater1_flag (first array coefficient, the HM context
   *   set is 0, greater1Ctx starts at 1) -> context G1 + 1 (+16 for chroma)
   *   if level abs >= 2: coeff_abs_level_greater2_flag -> G2 + 0 (+4 chroma)
   *   then one bypass coeff_sign_flag.
   * Only levels with |level| <= 2 are planned, so no Rice remainder. */
  void single_dc_coefficient(int c_idx, int signed_level) {
    const int abs_level = signed_level < 0 ? -signed_level : signed_level;
    const int sign_bit = signed_level < 0 ? 1 : 0;
    const int g1 = (abs_level >= 2) ? 1 : 0;
    cab(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + (c_idx > 0 ? 16 : 0) + 1, g1);
    if (g1) {
      const int g2 = (abs_level >= 3) ? 1 : 0;
      cab(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER2_FLAG + (c_idx > 0 ? 4 : 0) + 0, g2);
    }
    bypass(sign_bit);
  }

  void encode_chroma_residual(const TuSpec& s, int c) {
    transform_skip_flag(c, s.skip[c]);
    if (s.inter) {
      const int use_rdpcm = (s.rdpcm_dir[c] >= 0) ? 1 : 0;
      explicit_rdpcm_flag(c, use_rdpcm);
      if (use_rdpcm) explicit_rdpcm_dir(c, s.rdpcm_dir[c]);
    }
    last_prefix_zero(c, s.log2n, false);
    last_prefix_zero(c, s.log2n, true);
    single_dc_coefficient(c, s.dc_level[c]);
  }

  void encode_tu(const TuSpec& s) {
    if (s.code_qp_delta) qp_delta_abs_zero();

    /* luma */
    if (s.cbf[0]) {
      transform_skip_flag(0, s.skip[0]);
      if (s.inter) {
        const int use_rdpcm = (s.rdpcm_dir[0] >= 0) ? 1 : 0;
        explicit_rdpcm_flag(0, use_rdpcm);
        if (use_rdpcm) explicit_rdpcm_dir(0, s.rdpcm_dir[0]);
      }
      last_prefix_zero(0, s.log2n, false);
      last_prefix_zero(0, s.log2n, true);
      single_dc_coefficient(0, s.dc_level[0]);
    }

    /* chroma section (YUV444 always takes the shared path) */
    if (s.cross_active) {
      cross_scale_abs(0, s.scale_log[1]);
      if (s.scale_log[1] != 0) cross_scale_sign(0, s.scale_sign[1]);
    }
    if (s.cbf[1]) encode_chroma_residual(s, 1);

    if (s.cross_active) {
      cross_scale_abs(1, s.scale_log[2]);
      if (s.scale_log[2] != 0) cross_scale_sign(1, s.scale_sign[2]);
    }
    if (s.cbf[2]) encode_chroma_residual(s, 2);
  }

private:
  CABAC_encoder_bitstream& enc_;
};

/* ------------------------------------------------------------------ */
/* Real decoder fixture: SPS/PPS + de265_image + thread_context + CABAC */
/* ------------------------------------------------------------------ */

struct HarnessConfig {
  int W = 8, H = 8;
  int bd = 8;
  int init_type = 1;       /* CABAC init type shared by encoder/decoder models */
  int qp_context = 26;     /* slice SliceQPY / context QPY; chosen so the real
                              QP derivation yields qPYPrime == 26 for 8 and 10 bit */
  bool cross = true;
  bool explicit_rdpcm = true;
  bool implicit_rdpcm = true;
};

struct TuHarness {
  HarnessConfig cfg;
  bool ok = true;

  std::shared_ptr<seq_parameter_set> sps;
  std::shared_ptr<pic_parameter_set> pps;
  decoder_context dctx;
  de265_image img;
  slice_segment_header shdr;
  thread_context tctx;

  context_model_table enc_models;
  CABAC_encoder_bitstream enc;
  std::vector<uint8_t> raw_stream;

  explicit TuHarness(const HarnessConfig& c) : cfg(c) {
    de265_init();

    sps = std::make_shared<seq_parameter_set>();
    sps->set_defaults();
    sps->chroma_format_idc = CHROMA_444;
    sps->bit_depth_luma = static_cast<uint8_t>(cfg.bd);
    sps->bit_depth_chroma = static_cast<uint8_t>(cfg.bd);
    sps->set_resolution(cfg.W, cfg.H);
    /* 8x8 minimum CB / CTB, transform blocks 4x4..8x8 (default matrices). */
    sps->set_CB_log2size_range(3, 3);
    sps->set_TB_log2size_range(2, 3);
    sps->max_transform_hierarchy_depth_inter = 1;
    sps->max_transform_hierarchy_depth_intra = 1;
    sps->range_extension.implicit_rdpcm_enabled_flag = cfg.implicit_rdpcm ? 1 : 0;
    sps->range_extension.explicit_rdpcm_enabled_flag = cfg.explicit_rdpcm ? 1 : 0;
    /* Keep corner intra reference filtering trivial and independently derivable. */
    sps->range_extension.intra_smoothing_disabled_flag = 1;
    if (sps->compute_derived_values() != DE265_OK) { ok = false; return; }

    pps = std::make_shared<pic_parameter_set>();
    pps->set_defaults();
    pps->sps = sps;
    pps->sign_data_hiding_flag = 0;
    pps->transform_skip_enabled_flag = 1;
    pps->cu_qp_delta_enabled_flag = 1;
    pps->diff_cu_qp_delta_depth = 0;
    pps->range_extension.cross_component_prediction_enabled_flag = cfg.cross ? 1 : 0;
    pps->range_extension.log2_max_transform_skip_block_size = 3; /* up to 8x8 */
    pps->set_derived_values(sps.get());

    if (img.alloc_image(cfg.W, cfg.H, de265_chroma_444, sps, true,
                        &dctx, 0, nullptr, false) != DE265_OK) {
      ok = false; return;
    }
    img.set_headers(nullptr, sps, pps);

    shdr.pps = pps;
    shdr.slice_type = (cfg.init_type == 0) ? SLICE_TYPE_I : SLICE_TYPE_P;
    shdr.initType = cfg.init_type;
    shdr.SliceQPY = cfg.qp_context;
    shdr.SliceAddrRS = 0;
    shdr.cu_chroma_qp_offset_enabled_flag = 0;

    tctx.decctx = &dctx;
    tctx.img = &img;
    tctx.shdr = &shdr;
    tctx.cu_transquant_bypass_flag = 0;
    tctx.CtbAddrInTS = 0;
    tctx.CtbAddrInRS = 0;
    tctx.CtbX = 0;
    tctx.CtbY = 0;
    tctx.currentQG_x = -1;
    tctx.currentQG_y = -1;
    std::memset(tctx.StatCoeff, 0, sizeof(tctx.StatCoeff));
    tctx.ctx_model.init(cfg.init_type, cfg.qp_context);

    enc_models.init(cfg.init_type, cfg.qp_context);
    enc.set_context_models(&enc_models);
  }

  void encode_tu(const TuSpec& s) {
    CabacPlanWriter writer(enc);
    writer.encode_tu(s);
  }

  /* Canonical CABAC termination + RBSP trailing bits, then strip the
   * emulation-prevention bytes that CABAC_encoder_bitstream inserts (the NAL
   * layer performs the inverse removal before the decoder sees slice data). */
  void finish_encoding() {
    enc.write_CABAC_term_bit(1);
    enc.flush_CABAC();
    enc.add_trailing_bits();
    enc.flush_VLC();
    raw_stream = remove_emulation_prevention(enc.data(), static_cast<size_t>(enc.size()));

    tctx.cabac_decoder.init(raw_stream.data(), static_cast<int>(raw_stream.size()));
    tctx.cabac_decoder.init_CABAC();
  }

  int decode_tu(const TuSpec& s) {
    return read_transform_unit(&tctx, s.x, s.y, s.x, s.y, s.x, s.y,
                               s.log2n, 0, 0, s.cbf[0], s.cbf[1], s.cbf[2]);
  }
};

/* ------------------------------------------------------------------ */
/* Model-driven comparison of one planned TU against the real image     */
/* ------------------------------------------------------------------ */

bool model_check_spec(const char* case_name, TuHarness& h, const TuSpec& s,
                      const std::array<std::vector<int>, 3>& pred_snapshot) {
  const int bd = h.cfg.bd;
  const int n = s.n;
  const int log2n = s.log2n;
  const int qp[3] = { h.tctx.qPYPrime, h.tctx.qPCbPrime, h.tctx.qPCrPrime };

  std::array<std::vector<int16_t>, 3> levels;
  for (int c = 0; c < 3; ++c) {
    levels[c].assign(static_cast<size_t>(n) * n, 0);
    if (s.dc_level[c] != 0) levels[c][0] = static_cast<int16_t>(s.dc_level[c]);
  }

  auto rdpcm_mode_for = [&](int c) {
    if (s.inter) {
      return s.rdpcm_dir[c] >= 0 ? (s.rdpcm_dir[c] ? 2 : 1) : 0;
    }
    if (c == 0) return s.intra_mode == 26 ? 2 : (s.intra_mode == 10 ? 1 : 0);
    return 0;
  };

  std::array<std::vector<int32_t>, 3> residual;

  const bool luma_skip = s.cbf[0] != 0 && s.skip[0] != 0;
  residual[0] = rext::build_component_residual(
      levels[0].data(), n, log2n, bd, qp[0], luma_skip,
      luma_skip ? rdpcm_mode_for(0) : 0, nullptr, 0, bd);

  for (int c = 1; c <= 2; ++c) {
    const bool chroma_skip = s.cbf[c] != 0 && s.skip[c] != 0;
    const int scale = s.cross_active ? s.resolved_scale(c) : 0;
    residual[c] = rext::build_component_residual(
        levels[c].data(), n, log2n, bd, qp[c], chroma_skip,
        chroma_skip ? rdpcm_mode_for(c) : 0, &residual[0], scale, bd);
  }

  for (int c = 0; c < 3; ++c) {
    std::vector<int> pred;
    if (!s.inter) {
      pred = rext::intra_corner_prediction(s.intra_mode, n, bd, c);
    } else {
      pred = pred_snapshot[c];
    }
    const std::vector<int> expected =
        rext::reconstruct_block(pred, residual[c], n, bd);
    if (!rext::compare_plane_rect(case_name, c, bd,
                                  h.img.get_image_plane(c),
                                  h.img.get_image_stride(c),
                                  s.x, s.y, n, n, expected)) {
      return false;
    }
  }
  return true;
}

/* Snapshot the plane rectangles that hold the INTER prediction before decode. */
std::array<std::vector<int>, 3> snapshot_preds(TuHarness& h, const TuSpec& s) {
  std::array<std::vector<int>, 3> snap;
  for (int c = 0; c < 3; ++c)
    snap[c] = read_plane_rect(h.img, c, s.x, s.y, s.n, s.n);
  return snap;
}

/* Mark the 8x8 CB cell covering each TU origin as INTER, exactly as the real
 * coding-unit path records PredMode before read_transform_unit().  The direct
 * harness drives read_transform_unit() itself, so the metadata must be set at
 * the CB origin the decoder queries (get_pred_mode(x0,y0)). */
void mark_inter_cbs(TuHarness& h, std::initializer_list<std::pair<int,int>> origins) {
  for (auto [x, y] : origins) h.img.set_pred_mode(x, y, 3, MODE_INTER);
}

/* ------------------------------------------------------------------ */
/* Reference (inter MC) fixture                                          */
/* ------------------------------------------------------------------ */

struct McTestContext : public base_context {
  const de265_image* ref_image = nullptr;
  const de265_image* get_image(uint16_t frame_id) const override {
    return frame_id == 0 ? ref_image : nullptr;
  }
  bool has_image(uint16_t frame_id) const override {
    return frame_id == 0 && ref_image != nullptr;
  }
};

std::unique_ptr<TuHarness> build_reference_harness(const char* case_name, int bd,
                                                   bool* ok) {
  HarnessConfig cfg;
  cfg.W = 24; cfg.H = 16; cfg.bd = bd;
  cfg.init_type = 1;
  cfg.qp_context = (bd == 8) ? 26 : 14;  /* -> qPYPrime/qPCPrime == 26 */
  cfg.cross = true;

  auto h = std::make_unique<TuHarness>(cfg);
  if (!h->ok) { *ok = false; return h; }

  write_reference_pattern(h->img, bd, cfg.W, cfg.H);
  mark_inter_cbs(*h, {{0, 0}});

  TuSpec s;
  s.x = 0; s.y = 0; s.n = 8; s.log2n = 3;
  s.inter = true;
  s.code_qp_delta = true;
  s.cross_active = true;
  s.cbf[0] = s.cbf[1] = s.cbf[2] = 1;
  s.skip[0] = s.skip[1] = s.skip[2] = 1;
  s.dc_level[0] = 1;
  s.scale_log[1] = 1; s.scale_sign[1] = 0; s.dc_level[1] = 1;   /* Cb scale +1 */
  s.scale_log[2] = 2; s.scale_sign[2] = 1; s.dc_level[2] = -1;   /* Cr scale -2 */

  const auto preds = snapshot_preds(*h, s);
  h->encode_tu(s);
  h->finish_encoding();
  if (h->decode_tu(s) != DE265_OK) { *ok = false; return h; }
  if (!model_check_spec(case_name, *h, s, preds)) { *ok = false; return h; }

  /* The reconstructed picture is wired into a real RefPicList as L0 reference;
   * generate_inter_prediction_samples() only accepts pictures whose PicState
   * is a used-reference state (the DPB sets this during reference-picture
   * management in a full decode). */
  h->img.PicState = UsedForShortTermReference;

  *ok = true;
  return h;
}

/* ------------------------------------------------------------------ */
/* Syntax group cases                                                   */
/* ------------------------------------------------------------------ */

int case_syntax_4x4_adjacent_scales() {
  HarnessConfig cfg;
  cfg.W = 8; cfg.H = 8; cfg.bd = 8; cfg.init_type = 1; cfg.qp_context = 26;
  TuHarness h(cfg);
  TASK_CHECK(h.ok);

  fill_plane_constant(h.img, 0, 160);
  fill_plane_constant(h.img, 1, 120);
  fill_plane_constant(h.img, 2, 200);
  mark_inter_cbs(h, {{0, 0}, {4, 0}});

  TuSpec a;
  a.x = 0; a.y = 0; a.n = 4; a.log2n = 2;
  a.code_qp_delta = true; a.cross_active = true;
  a.dc_level[0] = +1;
  a.scale_log[1] = 1; a.scale_sign[1] = 0; a.dc_level[1] = +1;
  a.scale_log[2] = 2; a.scale_sign[2] = 1; a.dc_level[2] = -1;

  TuSpec b;
  b.x = 4; b.y = 0; b.n = 4; b.log2n = 2;
  b.code_qp_delta = false; b.cross_active = true;
  b.dc_level[0] = -1;
  b.scale_log[1] = 0; b.dc_level[1] = +1;   /* scale explicitly 0 */
  b.scale_log[2] = 0; b.dc_level[2] = +1;

  const auto pred_a = snapshot_preds(h, a);
  const auto pred_b = snapshot_preds(h, b);
  h.encode_tu(a);
  h.encode_tu(b);
  h.finish_encoding();

  TASK_CHECK(h.decode_tu(a) == DE265_OK);
  TASK_CHECK(h.tctx.nCoeff[0] == 1 && h.tctx.coeffList[0][0] == +1);
  TASK_CHECK(h.tctx.nCoeff[1] == 1 && h.tctx.coeffList[1][0] == +1);
  TASK_CHECK(h.tctx.nCoeff[2] == 1 && h.tctx.coeffList[2][0] == -1);
  /* Last cross scale read in TU A is the Cr scale (-2). */
  TASK_CHECK(h.tctx.ResScaleVal == -2);
  TASK_CHECK(model_check_spec("syntax_4x4_adjacent_scales", h, a, pred_a));

  TASK_CHECK(h.decode_tu(b) == DE265_OK);
  TASK_CHECK(h.tctx.nCoeff[0] == 1 && h.tctx.coeffList[0][0] == -1);
  TASK_CHECK(h.tctx.ResScaleVal == 0);  /* scale state must not carry to next TU */
  TASK_CHECK(model_check_spec("syntax_4x4_adjacent_scales", h, b, pred_b));
  return 0;
}

int case_syntax_8x8_state_switch() {
  HarnessConfig cfg;
  cfg.W = 16; cfg.H = 8; cfg.bd = 8; cfg.init_type = 1; cfg.qp_context = 26;
  TuHarness h(cfg);
  TASK_CHECK(h.ok);

  fill_plane_constant(h.img, 0, 150);
  fill_plane_constant(h.img, 1, 100);
  fill_plane_constant(h.img, 2, 190);
  mark_inter_cbs(h, {{0, 0}, {8, 0}});

  /* TU A (0,0), 8x8: luma CBF=1 with negative DC; Cb CBF=0 but scale -1;
   * Cr CBF=1 with scale +1. */
  TuSpec a;
  a.x = 0; a.y = 0; a.n = 8; a.log2n = 3;
  a.code_qp_delta = true; a.cross_active = true;
  a.cbf[0] = 1; a.cbf[1] = 0; a.cbf[2] = 1;
  a.skip[1] = 0;
  a.dc_level[0] = -1;
  a.scale_log[1] = 1; a.scale_sign[1] = 1;   /* Cb ResScaleVal = -1, CBF 0 */
  a.dc_level[2] = +1;
  a.scale_log[2] = 1; a.scale_sign[2] = 0;   /* Cr ResScaleVal = +1 */

  /* TU B (8,0): all CBF zero -> no syntax at all; luma CBF zero disables
   * cross-component prediction for this TU. */
  TuSpec b;
  b.x = 8; b.y = 0; b.n = 8; b.log2n = 3;
  b.code_qp_delta = false; b.cross_active = false;
  b.cbf[0] = b.cbf[1] = b.cbf[2] = 0;
  b.skip[0] = b.skip[1] = b.skip[2] = 0;

  const auto pred_a = snapshot_preds(h, a);
  const auto pred_b = snapshot_preds(h, b);
  h.encode_tu(a);
  h.encode_tu(b);
  h.finish_encoding();

  TASK_CHECK(h.decode_tu(a) == DE265_OK);
  TASK_CHECK(h.tctx.ResScaleVal == +1);  /* final scale of TU A is Cr +1 */
  TASK_CHECK(model_check_spec("syntax_8x8_state_switch", h, a, pred_a));

  TASK_CHECK(h.decode_tu(b) == DE265_OK);
  TASK_CHECK(h.tctx.ResScaleVal == 0);   /* reset at TU entry / no cross */
  TASK_CHECK(model_check_spec("syntax_8x8_state_switch", h, b, pred_b));
  return 0;
}

/* ------------------------------------------------------------------ */
/* Residual group cases                                                 */
/* ------------------------------------------------------------------ */

int case_residual_cross_scales_8bit() {
  HarnessConfig cfg;
  cfg.W = 8; cfg.H = 8; cfg.bd = 8; cfg.init_type = 1; cfg.qp_context = 26;
  TuHarness h(cfg);
  TASK_CHECK(h.ok);

  fill_plane_constant(h.img, 0, 200);
  fill_plane_constant(h.img, 1, 120);
  fill_plane_constant(h.img, 2, 200);
  mark_inter_cbs(h, {{0, 0}});

  TuSpec s;
  s.x = 0; s.y = 0; s.n = 8; s.log2n = 3;
  s.code_qp_delta = true; s.cross_active = true;
  /* Luma signed residual at DC is -13 after dequant+skip scaling. */
  s.dc_level[0] = -1;
  /* Cb: own DC +1 (+13), scale +1 -> (+1 * -13) >> 3 = -2. */
  s.scale_log[1] = 1; s.scale_sign[1] = 0; s.dc_level[1] = +1;
  /* Cr: own DC -1 (-13), scale -2 -> (-2 * -13) >> 3 = +3. */
  s.scale_log[2] = 2; s.scale_sign[2] = 1; s.dc_level[2] = -1;

  const auto preds = snapshot_preds(h, s);
  h.encode_tu(s);
  h.finish_encoding();
  TASK_CHECK(h.decode_tu(s) == DE265_OK);
  TASK_CHECK(h.tctx.qPYPrime == 26 && h.tctx.qPCbPrime == 26 && h.tctx.qPCrPrime == 26);
  TASK_CHECK(model_check_spec("residual_cross_scales_8bit", h, s, preds));
  return 0;
}

int case_residual_zero_cbf_10bit_sequence() {
  HarnessConfig cfg;
  cfg.W = 24; cfg.H = 8; cfg.bd = 10; cfg.init_type = 1; cfg.qp_context = 14;
  TuHarness h(cfg);
  TASK_CHECK(h.ok);

  /* Extreme fills drive end-stage clipping: luma at 1023, Cb at 0. */
  fill_plane_constant(h.img, 0, 1023);
  fill_plane_constant(h.img, 1, 0);
  fill_plane_constant(h.img, 2, 500);
  mark_inter_cbs(h, {{0, 0}, {8, 0}, {16, 0}});

  /* TU 0 at (0,0): 10-bit, luma DC level +2 -> raw residual +25 (saturates
   * the 1023 prediction at the top).  Cb CBF=0 with scale -1: cross term
   * (-1*25)>>3 = -4 clips the 0 prediction to 0.  Cr CBF=0 with scale +2:
   * (2*25)>>3 = +6 -> 506 (the observable zero-CBF cross sample). */
  TuSpec a;
  a.x = 0; a.y = 0; a.n = 8; a.log2n = 3;
  a.code_qp_delta = true; a.cross_active = true;
  a.cbf[0] = 1; a.cbf[1] = 0; a.cbf[2] = 0;
  a.skip[1] = 0; a.skip[2] = 0;
  a.dc_level[0] = +2;
  a.scale_log[1] = 1; a.scale_sign[1] = 1;
  a.scale_log[2] = 2; a.scale_sign[2] = 0;

  /* TU 1 at (8,0): scale explicitly coded 0 for both chroma; normal coded
   * chroma coefficients must not inherit TU 0's scale state. */
  TuSpec b;
  b.x = 8; b.y = 0; b.n = 8; b.log2n = 3;
  b.code_qp_delta = false; b.cross_active = true;
  b.dc_level[0] = +1;
  b.scale_log[1] = 0; b.dc_level[1] = +1;
  b.scale_log[2] = 0; b.dc_level[2] = -1;

  /* TU 2 at (16,0): luma CBF zero -> no syntax, no cross, plane untouched. */
  TuSpec c;
  c.x = 16; c.y = 0; c.n = 8; c.log2n = 3;
  c.code_qp_delta = false; c.cross_active = false;
  c.cbf[0] = c.cbf[1] = c.cbf[2] = 0;
  c.skip[0] = c.skip[1] = c.skip[2] = 0;

  const auto pa = snapshot_preds(h, a);
  const auto pb = snapshot_preds(h, b);
  const auto pc = snapshot_preds(h, c);
  h.encode_tu(a);
  h.encode_tu(b);
  h.encode_tu(c);
  h.finish_encoding();

  TASK_CHECK(h.decode_tu(a) == DE265_OK);
  TASK_CHECK(h.tctx.qPYPrime == 26 && h.tctx.qPCbPrime == 26 && h.tctx.qPCrPrime == 26);
  TASK_CHECK(model_check_spec("residual_zero_cbf_10bit_sequence", h, a, pa));

  TASK_CHECK(h.decode_tu(b) == DE265_OK);
  TASK_CHECK(h.tctx.ResScaleVal == 0);
  TASK_CHECK(model_check_spec("residual_zero_cbf_10bit_sequence", h, b, pb));

  TASK_CHECK(h.decode_tu(c) == DE265_OK);
  TASK_CHECK(h.tctx.ResScaleVal == 0);
  TASK_CHECK(model_check_spec("residual_zero_cbf_10bit_sequence", h, c, pc));
  return 0;
}

int case_residual_explicit_rdpcm_hv_4x4() {
  HarnessConfig cfg;
  cfg.W = 8; cfg.H = 8; cfg.bd = 8; cfg.init_type = 1; cfg.qp_context = 26;
  cfg.cross = false;  /* isolate explicit RDPCM direction interaction */
  TuHarness h(cfg);
  TASK_CHECK(h.ok);

  fill_plane_constant(h.img, 0, 160);
  fill_plane_constant(h.img, 1, 100);
  fill_plane_constant(h.img, 2, 100);
  mark_inter_cbs(h, {{0, 0}});

  /* TU A (0,0): explicit RDPCM dir=0 -> horizontal cumulative.  One negative
   * DC term (-13) at raster (0,0) is prefix-summed along row 0, so the whole
   * row becomes [-13,-13,-13,-13] (the zero terms keep the running sum). */
  TuSpec a;
  a.x = 0; a.y = 0; a.n = 4; a.log2n = 2;
  a.code_qp_delta = true; a.cross_active = false;
  a.cbf[1] = a.cbf[2] = 0;
  a.skip[1] = a.skip[2] = 0;
  a.rdpcm_dir[0] = 0;
  a.dc_level[0] = -1;

  /* TU B (4,0): dir=1 -> vertical cumulative; positive DC term (+13) spreads
   * down column 0 of its local block. */
  TuSpec b;
  b.x = 4; b.y = 0; b.n = 4; b.log2n = 2;
  b.code_qp_delta = false; b.cross_active = false;
  b.cbf[1] = b.cbf[2] = 0;
  b.skip[1] = b.skip[2] = 0;
  b.rdpcm_dir[0] = 1;
  b.dc_level[0] = +1;

  const auto pa = snapshot_preds(h, a);
  const auto pb = snapshot_preds(h, b);
  h.encode_tu(a);
  h.encode_tu(b);
  h.finish_encoding();

  TASK_CHECK(h.decode_tu(a) == DE265_OK);
  TASK_CHECK(h.tctx.explicit_rdpcm_flag == 1);
  TASK_CHECK(h.tctx.explicit_rdpcm_dir == 0);
  TASK_CHECK(model_check_spec("residual_explicit_rdpcm_hv_4x4", h, a, pa));

  TASK_CHECK(h.decode_tu(b) == DE265_OK);
  TASK_CHECK(h.tctx.explicit_rdpcm_dir == 1);
  TASK_CHECK(model_check_spec("residual_explicit_rdpcm_hv_4x4", h, b, pb));
  return 0;
}

int run_intra_implicit_rdpcm(const char* case_name, int intra_mode, int dc_level) {
  HarnessConfig cfg;
  cfg.W = 8; cfg.H = 8; cfg.bd = 8; cfg.init_type = 0; cfg.qp_context = 26;
  cfg.cross = false;
  TuHarness h(cfg);
  TASK_CHECK(h.ok);

  h.img.set_pred_mode(0, 0, 3, MODE_INTRA);
  h.img.set_IntraPredMode(0, 0, 3, static_cast<IntraPredMode>(intra_mode));
  h.img.set_IntraPredModeC(0, 0, 3, INTRA_DC, false);

  TuSpec s;
  s.x = 0; s.y = 0; s.n = 8; s.log2n = 3;
  s.inter = false;
  s.intra_mode = intra_mode;
  s.code_qp_delta = true;
  s.cross_active = false;
  s.cbf[0] = 1; s.cbf[1] = 0; s.cbf[2] = 0;
  s.skip[1] = s.skip[2] = 0;
  s.dc_level[0] = dc_level;

  const auto preds = snapshot_preds(h, s);  /* unused for intra (model predicts) */
  h.encode_tu(s);
  h.finish_encoding();
  TASK_CHECK(h.decode_tu(s) == DE265_OK);
  TASK_CHECK(model_check_spec(case_name, h, s, preds));
  return 0;
}

int case_residual_intra_implicit_rdpcm_h_8x8() {
  /* Intra mode 10 selects horizontal implicit RDPCM (residualDpcm = 1). */
  return run_intra_implicit_rdpcm("residual_intra_implicit_rdpcm_h_8x8", 10, -1);
}

int case_residual_intra_implicit_rdpcm_v_8x8() {
  /* Intra mode 26 selects vertical implicit RDPCM (residualDpcm = 2). */
  return run_intra_implicit_rdpcm("residual_intra_implicit_rdpcm_v_8x8", 26, +1);
}

/* ------------------------------------------------------------------ */
/* Reference (real RefPicList / generate_inter_prediction_samples)     */
/* ------------------------------------------------------------------ */

int case_reference_mc_fullpel_8bit_sentinels() {
  bool ref_ok = false;
  std::unique_ptr<TuHarness> h =
      build_reference_harness("reference_mc_fullpel_8bit_sentinels", 8, &ref_ok);
  TASK_CHECK(ref_ok);

  const int bd = 8;
  const int W = 24, H = 16;

  /* Independent prediction reference copied from the reconstructed image. */
  std::vector<int> ref_plane[3];
  ptrdiff_t ref_stride[3] = {0, 0, 0};
  for (int c = 0; c < 3; ++c) {
    ref_stride[c] = h->img.get_image_stride(c);
    ref_plane[c].resize(static_cast<size_t>(ref_stride[c]) * H);
    const uint8_t* p = h->img.get_image_plane(c);
    for (int y = 0; y < H; ++y)
      for (ptrdiff_t x = 0; x < ref_stride[c]; ++x)
        ref_plane[c][static_cast<size_t>(y) * ref_stride[c] + x] =
            p[static_cast<ptrdiff_t>(y) * ref_stride[c] + x];
  }

  /* Successor P picture with widened stride so row-end padding exists. */
  de265_image target;
  TASK_CHECK(target.alloc_image(W, H, de265_chroma_444, h->sps, true,
                                &h->dctx, 0, nullptr, false) == DE265_OK);
  target.set_headers(nullptr, h->sps, h->pps);

  const int sentinel = 0xA5;
  for (int c = 0; c < 3; ++c) {
    const ptrdiff_t st = target.get_image_stride(c);
    uint8_t* p = target.get_image_plane(c);
    for (int y = 0; y < H; ++y)
      for (ptrdiff_t x = 0; x < st; ++x)
        p[static_cast<ptrdiff_t>(y) * st + x] = static_cast<uint8_t>(sentinel);
  }

  /* Real RefPicList/refIdx wiring: L0 ref index 0 -> the reconstructed image
   * through the test base_context::get_image() override. */
  slice_segment_header msh;
  msh.pps = h->pps;
  msh.slice_type = SLICE_TYPE_P;
  msh.initType = 1;
  msh.RefPicList[0][0] = 0;

  McTestContext mcctx;
  mcctx.ref_image = &h->img;

  PBMotion vi{};
  vi.predFlag[0] = 1;
  vi.predFlag[1] = 0;
  vi.refIdx[0] = 0;
  vi.refIdx[1] = 0;
  vi.mv[0].x = 8;   /* quarter-luma units: +2 full pel x */
  vi.mv[0].y = 4;   /* +1 full pel y */

  /* PB at picture (4,4), 8x8; integer MV makes the real path take the
   * full-pel copy/shift kernels.  Source origin in the reference is (6,5). */
  generate_inter_prediction_samples(&mcctx, &msh, &target,
                                     0, 0, /*xB=*/4, /*yB=*/4,
                                     /*nCS=*/8, 8, 8, &vi);

  const int bx = 4, by = 4, bw = 8, bh = 8;
  for (int c = 0; c < 3; ++c) {
    const std::vector<int> expected = rext::mc_fullpel_plane(
        ref_plane[c], W, H, static_cast<int>(ref_stride[c]), bd,
        bw, bh, /*src_x=*/6, /*src_y=*/5);
    TASK_CHECK(rext::compare_plane_rect(
        "reference_mc_fullpel_8bit_sentinels", c, bd,
        target.get_image_plane(c), target.get_image_stride(c),
        bx, by, bw, bh, expected));
  }

  /* Canaries outside the PB rectangle, including the row-end/stride gap. */
  for (int c = 0; c < 3; ++c) {
    const ptrdiff_t st = target.get_image_stride(c);
    TASK_CHECK(rext::check_sentinel_rect(
        "reference_mc_fullpel_8bit_sentinels", c, bd,
        target.get_image_plane(c), st, 0, 0, static_cast<int>(st), by, sentinel));
    TASK_CHECK(rext::check_sentinel_rect(
        "reference_mc_fullpel_8bit_sentinels", c, bd,
        target.get_image_plane(c), st, 0, by + bh, static_cast<int>(st), H - (by + bh), sentinel));
    TASK_CHECK(rext::check_sentinel_rect(
        "reference_mc_fullpel_8bit_sentinels", c, bd,
        target.get_image_plane(c), st, 0, by, bx, bh, sentinel));
    TASK_CHECK(rext::check_sentinel_rect(
        "reference_mc_fullpel_8bit_sentinels", c, bd,
        target.get_image_plane(c), st, bx + bw, by, static_cast<int>(st) - (bx + bw), bh, sentinel));
  }
  return 0;
}

int case_reference_mc_fullpel_10bit_sentinels() {
  bool ref_ok = false;
  std::unique_ptr<TuHarness> h =
      build_reference_harness("reference_mc_fullpel_10bit_sentinels", 10, &ref_ok);
  TASK_CHECK(ref_ok);

  const int bd = 10;
  const int W = 24, H = 16;
  const int sentinel = 0x0A5;

  std::vector<int> ref_plane[3];
  ptrdiff_t ref_stride[3] = {0, 0, 0};
  for (int c = 0; c < 3; ++c) {
    ref_stride[c] = h->img.get_image_stride(c);
    ref_plane[c].resize(static_cast<size_t>(ref_stride[c]) * H);
    const uint16_t* p = reinterpret_cast<const uint16_t*>(h->img.get_image_plane(c));
    for (int y = 0; y < H; ++y)
      for (ptrdiff_t x = 0; x < ref_stride[c]; ++x)
        ref_plane[c][static_cast<size_t>(y) * ref_stride[c] + x] =
            p[static_cast<ptrdiff_t>(y) * ref_stride[c] + x];
  }

  de265_image target;
  TASK_CHECK(target.alloc_image(W, H, de265_chroma_444, h->sps, true,
                                &h->dctx, 0, nullptr, false) == DE265_OK);
  target.set_headers(nullptr, h->sps, h->pps);

  for (int c = 0; c < 3; ++c) {
    const ptrdiff_t st = target.get_image_stride(c);
    uint16_t* p = reinterpret_cast<uint16_t*>(target.get_image_plane(c));
    for (int y = 0; y < H; ++y)
      for (ptrdiff_t x = 0; x < st; ++x)
        p[static_cast<ptrdiff_t>(y) * st + x] = static_cast<uint16_t>(sentinel);
  }

  slice_segment_header msh;
  msh.pps = h->pps;
  msh.slice_type = SLICE_TYPE_P;
  msh.initType = 1;
  msh.RefPicList[0][0] = 0;

  McTestContext mcctx;
  mcctx.ref_image = &h->img;

  PBMotion vi{};
  vi.predFlag[0] = 1;
  vi.predFlag[1] = 0;
  vi.refIdx[0] = 0;
  vi.mv[0].x = 8;
  vi.mv[0].y = 4;

  generate_inter_prediction_samples(&mcctx, &msh, &target,
                                     0, 0, 4, 4, 8, 8, 8, &vi);

  const int bx = 4, by = 4, bw = 8, bh = 8;
  for (int c = 0; c < 3; ++c) {
    const std::vector<int> expected = rext::mc_fullpel_plane(
        ref_plane[c], W, H, static_cast<int>(ref_stride[c]), bd,
        bw, bh, 6, 5);
    TASK_CHECK(rext::compare_plane_rect(
        "reference_mc_fullpel_10bit_sentinels", c, bd,
        target.get_image_plane(c), target.get_image_stride(c),
        bx, by, bw, bh, expected));
  }

  for (int c = 0; c < 3; ++c) {
    const ptrdiff_t st = target.get_image_stride(c);
    TASK_CHECK(rext::check_sentinel_rect(
        "reference_mc_fullpel_10bit_sentinels", c, bd,
        target.get_image_plane(c), st, 0, 0, static_cast<int>(st), by, sentinel));
    TASK_CHECK(rext::check_sentinel_rect(
        "reference_mc_fullpel_10bit_sentinels", c, bd,
        target.get_image_plane(c), st, 0, by + bh, static_cast<int>(st), H - (by + bh), sentinel));
    TASK_CHECK(rext::check_sentinel_rect(
        "reference_mc_fullpel_10bit_sentinels", c, bd,
        target.get_image_plane(c), st, 0, by, bx, bh, sentinel));
    TASK_CHECK(rext::check_sentinel_rect(
        "reference_mc_fullpel_10bit_sentinels", c, bd,
        target.get_image_plane(c), st, bx + bw, by, static_cast<int>(st) - (bx + bw), bh, sentinel));
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Case table registration (consumed by task_support/driver.c)          */
/* ------------------------------------------------------------------ */

}  // namespace

const struct task_case task_cases[] = {
  { "syntax",   "syntax_4x4_adjacent_scales",        case_syntax_4x4_adjacent_scales },
  { "syntax",   "syntax_8x8_state_switch",           case_syntax_8x8_state_switch },
  { "residual", "residual_cross_scales_8bit",        case_residual_cross_scales_8bit },
  { "residual", "residual_zero_cbf_10bit_sequence",  case_residual_zero_cbf_10bit_sequence },
  { "residual", "residual_explicit_rdpcm_hv_4x4",    case_residual_explicit_rdpcm_hv_4x4 },
  { "residual", "residual_intra_implicit_rdpcm_h_8x8", case_residual_intra_implicit_rdpcm_h_8x8 },
  { "residual", "residual_intra_implicit_rdpcm_v_8x8", case_residual_intra_implicit_rdpcm_v_8x8 },
  { "reference", "reference_mc_fullpel_8bit_sentinels",  case_reference_mc_fullpel_8bit_sentinels },
  { "reference", "reference_mc_fullpel_10bit_sentinels",  case_reference_mc_fullpel_10bit_sentinels },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
