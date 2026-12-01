// Focused scratch: reproduce syntax case A (single 4x4 TU) using the real
// case harness/writer code via inclusion.
#include <cstdio>
#include "tests/rext_residual_cases.cc"

int task_check(int value, const char*, const char*, int) { return value; }

int main() {
  HarnessConfig cfg;
  cfg.W = 8; cfg.H = 8; cfg.bd = 8; cfg.init_type = 1; cfg.qp_context = 26;
  TuHarness h(cfg);
  std::printf("h.ok=%d\n", (int)h.ok);

  fill_plane_constant(h.img, 0, 160);
  fill_plane_constant(h.img, 1, 120);
  fill_plane_constant(h.img, 2, 200);
  h.img.fill_pred_mode(MODE_INTER);
  h.img.set_pred_mode(0, 0, 3, MODE_INTER);
  std::printf("after set_pred_mode pred(0,0)=%d\n", (int)h.img.get_pred_mode(0, 0));

  TuSpec a;
  a.x = 0; a.y = 0; a.n = 4; a.log2n = 2;
  a.code_qp_delta = true; a.cross_active = true;
  a.dc_level[0] = +1;
  a.scale_log[1] = 1; a.scale_sign[1] = 0; a.dc_level[1] = +1;
  a.scale_log[2] = 2; a.scale_sign[2] = 1; a.dc_level[2] = -1;

  h.encode_tu(a);
  h.finish_encoding();
  std::printf("raw(%zu):", h.raw_stream.size());
  for (uint8_t b : h.raw_stream) std::printf(" %02x", b);
  std::printf("\n");

  std::printf("BEFORE DECODE pred(0,0)=%d sps_explicit_rdpcm=%d sps_implicit=%d pps_cross=%d transskip_en=%d maxskip=%d\n",
              (int)h.img.get_pred_mode(0, 0),
              (int)h.sps->range_extension.explicit_rdpcm_enabled_flag,
              (int)h.sps->range_extension.implicit_rdpcm_enabled_flag,
              (int)h.pps->range_extension.cross_component_prediction_enabled_flag,
              (int)h.pps->transform_skip_enabled_flag,
              (int)h.pps->Log2MaxTransformSkipSize);
  int rc = h.decode_tu(a);
  std::printf("ctx_model_base=%p\n", (void*)&h.tctx.ctx_model[0]);
  std::printf("rc=%d nCoeff=%d,%d,%d coeff0=%d,%d,%d ResScale=%d skip=%d,%d,%d\n",
              rc, h.tctx.nCoeff[0], h.tctx.nCoeff[1], h.tctx.nCoeff[2],
              h.tctx.coeffList[0][0], h.tctx.coeffList[1][0], h.tctx.coeffList[2][0],
              h.tctx.ResScaleVal,
              h.tctx.transform_skip_flag[0], h.tctx.transform_skip_flag[1], h.tctx.transform_skip_flag[2]);
  for (int c = 0; c < 3; ++c) {
    int st = (int)h.img.get_image_stride(c);
    const uint8_t* p = h.img.get_image_plane(c);
    std::printf("c%d:", c);
    for (int y = 0; y < 4; ++y) { std::printf(" "); for (int x = 0; x < 4; ++x) std::printf("%3d", p[y*st+x]); }
    std::printf("\n");
  }
  return 0;
}
