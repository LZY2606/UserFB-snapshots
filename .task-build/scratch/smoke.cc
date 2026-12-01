// Scratch smoke test: encode one hand-planned 8x8 YUV444 TU stream with
// CABAC_encoder_bitstream and drive the real read_transform_unit.
#include <cstdio>
#include <vector>
#include <cstdint>
#include <cstring>
#include "libde265/de265.h"
#include "libde265/sps.h"
#include "libde265/pps.h"
#include "libde265/image.h"
#include "libde265/decctx.h"
#include "libde265/slice.h"
#include "libde265/cabac.h"
#include "libde265/contextmodel.h"

int read_transform_unit(thread_context* tctx,
                        int x0, int y0, int xBase, int yBase,
                        int xCUBase, int yCUBase,
                        int log2TrafoSize, int trafoDepth, int blkIdx,
                        int cbf_luma, int cbf_cb, int cbf_cr);

static std::vector<uint8_t> unescape_ep(const uint8_t* d, size_t n) {
  std::vector<uint8_t> out;
  out.reserve(n);
  for (size_t i = 0; i < n; i++) {
    if (i + 2 < n && d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 3) {
      out.push_back(0); out.push_back(0); i += 2;
    } else out.push_back(d[i]);
  }
  return out;
}

int main() {
  de265_init();
  auto sps = std::make_shared<seq_parameter_set>();
  sps->set_defaults();
  sps->chroma_format_idc = 3;
  sps->bit_depth_luma = 8;
  sps->bit_depth_chroma = 8;
  sps->set_resolution(8, 8);
  sps->set_CB_log2size_range(3, 3);
  sps->set_TB_log2size_range(2, 3);
  sps->max_transform_hierarchy_depth_inter = 1;
  sps->max_transform_hierarchy_depth_intra = 1;
  sps->range_extension.implicit_rdpcm_enabled_flag = 1;
  sps->range_extension.explicit_rdpcm_enabled_flag = 1;
  if (sps->compute_derived_values() != DE265_OK) { printf("sps deriv fail\n"); return 1; }

  auto pps = std::make_shared<pic_parameter_set>();
  pps->set_defaults();
  pps->sps = sps;
  pps->transform_skip_enabled_flag = 1;
  pps->cu_qp_delta_enabled_flag = 1;
  pps->diff_cu_qp_delta_depth = 0;
  pps->range_extension.cross_component_prediction_enabled_flag = 1;
  pps->range_extension.log2_max_transform_skip_block_size = 3;
  pps->set_derived_values(sps.get());

  decoder_context dctx;
  de265_image img;
  de265_error e = img.alloc_image(8, 8, de265_chroma_444, sps, true, &dctx, 0, nullptr, false);
  if (e != DE265_OK) { printf("alloc fail %d\n", (int)e); return 2; }
  img.set_headers(nullptr, sps, pps);

  auto fill_plane = [&](int c, int val) {
    int st = (int)img.get_image_stride(c);
    uint8_t* p = img.get_image_plane(c);
    for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) p[y * st + x] = (uint8_t)val;
  };
  fill_plane(0, 160); fill_plane(1, 120); fill_plane(2, 200);
  img.set_pred_mode(0, 0, 3, MODE_INTER);

  slice_segment_header shdr;
  shdr.pps = pps;
  shdr.slice_type = SLICE_TYPE_P;
  shdr.initType = 1;
  shdr.SliceQPY = 26;
  shdr.SliceAddrRS = 0;

  thread_context tctx;
  tctx.decctx = &dctx; tctx.img = &img; tctx.shdr = &shdr;
  tctx.cu_transquant_bypass_flag = 0;
  tctx.CtbAddrInTS = 0; tctx.CtbAddrInRS = 0; tctx.CtbX = 0; tctx.CtbY = 0;
  tctx.currentQG_x = -1; tctx.currentQG_y = -1;
  memset(tctx.StatCoeff, 0, sizeof(tctx.StatCoeff));
  tctx.ctx_model.init(1, 26);

  CABAC_encoder_bitstream enc;
  context_model_table encModels;
  encModels.init(1, 26);
  enc.set_context_models(&encModels);
  auto CB = [&](int idx, int bit) { enc.write_CABAC_bit(idx, bit); };
  auto BP = [&](int bit) { enc.write_CABAC_bypass(bit); };

  CB(CONTEXT_MODEL_CU_QP_DELTA_ABS + 0, 0);

  // luma 8x8: skip=1, explicit rdpcm flag=0, last (0,0), one DC level +1
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 0, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 0, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 3, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 3, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 1, 0);
  BP(0);

  // Cb cross scale +1
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 0, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 1, 0);
  CB(CONTEXT_MODEL_RES_SCALE_SIGN_FLAG + 0, 0);
  // Cb: skip=1, rdpcm=0, last(0,0), DC +1
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 1, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 1, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 17, 0);
  BP(0);

  // Cr cross scale -2 (log2_abs_plus1=2 -> bins 1,1,0; sign=1)
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 4, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 5, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 6, 0);
  CB(CONTEXT_MODEL_RES_SCALE_SIGN_FLAG + 1, 1);
  // Cr: skip=1, rdpcm=0, last(0,0), DC -1
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 1, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 1, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 17, 0);
  BP(1);

  enc.write_CABAC_term_bit(1);
  enc.flush_CABAC();
  enc.add_trailing_bits();
  enc.flush_VLC();
  std::vector<uint8_t> raw = unescape_ep(enc.data(), (size_t)enc.size());
  printf("enc bytes=%d raw=%zu first:", enc.size(), raw.size());
  for (size_t i = 0; i < raw.size() && i < 12; i++) printf(" %02x", raw[i]);
  printf("\n");

  tctx.cabac_decoder.init(raw.data(), (int)raw.size());
  tctx.cabac_decoder.init_CABAC();
  int rc = read_transform_unit(&tctx, 0, 0, 0, 0, 0, 0, 3, 0, 0, 1, 1, 1);
  printf("rc=%d nCoeff=%d,%d,%d ResScale=%d qP=%d,%d,%d\n", rc,
         tctx.nCoeff[0], tctx.nCoeff[1], tctx.nCoeff[2], tctx.ResScaleVal,
         tctx.qPYPrime, tctx.qPCbPrime, tctx.qPCrPrime);
  for (int c = 0; c < 3; c++) {
    int st = (int)img.get_image_stride(c);
    uint8_t* p = img.get_image_plane(c);
    printf("c%d (0,0)=%d (1,0)=%d (0,1)=%d stride=%d\n", c, p[0], p[1], p[st], st);
  }
  printf("EXPECT luma(0,0)=173 cb(0,0)=131 cr(0,0)=190\n");
  return 0;
}
