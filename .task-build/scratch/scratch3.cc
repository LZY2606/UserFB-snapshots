// Scratch3: use TuHarness wiring (h.tctx.cabac_decoder + h.tctx.ctx_model)
// and manually decode the spec-A bin plan after finish_encoding(), bypassing
// read_transform_unit, to isolate table/decoder wiring from syntax branching.
#include <cstdio>
#include <vector>
#include "tests/rext_residual_cases.cc"

int task_check(int value, const char*, const char*, int) { return value; }

struct B { int idx; int bit; bool bp; };

int main() {
  HarnessConfig cfg;
  cfg.W = 8; cfg.H = 8; cfg.bd = 8; cfg.init_type = 1; cfg.qp_context = 26;
  TuHarness h(cfg);

  // Compare tctx model initial state vs a fresh table for a few indices.
  context_model_table fresh; fresh.init(1, 26);
  int diffs = 0;
  for (int i = 0; i < CONTEXT_MODEL_TABLE_LENGTH; ++i) {
    if (h.tctx.ctx_model[i].state != fresh[i].state ||
        h.tctx.ctx_model[i].MPSbit != fresh[i].MPSbit) {
      if (diffs < 5) std::printf("MODEL DIFF idx=%d h=(%d,%d) fresh=(%d,%d)\n", i,
        h.tctx.ctx_model[i].state, h.tctx.ctx_model[i].MPSbit,
        fresh[i].state, fresh[i].MPSbit);
      ++diffs;
    }
  }
  std::printf("model init diffs=%d\n", diffs);

  // Encode the same plan through the harness writer.
  TuSpec a;
  a.x = 0; a.y = 0; a.n = 4; a.log2n = 2;
  a.code_qp_delta = true; a.cross_active = true;
  a.dc_level[0] = +1;
  a.scale_log[1] = 1; a.scale_sign[1] = 0; a.dc_level[1] = +1;
  a.scale_log[2] = 2; a.scale_sign[2] = 1; a.dc_level[2] = -1;
  h.encode_tu(a);
  h.finish_encoding();

  // Build expected bin list (mirrors CabacPlanWriter output order).
  std::vector<B> bins;
  auto CB = [&](int idx, int bit){ bins.push_back({idx,bit,false}); };
  auto BP = [&](int bit){ bins.push_back({-1,bit,true}); };
  CB(CONTEXT_MODEL_CU_QP_DELTA_ABS + 0, 0);
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 0, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 0, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 0, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 0, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 1, 0);
  BP(0);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 0, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 1, 0);
  CB(CONTEXT_MODEL_RES_SCALE_SIGN_FLAG + 0, 0);
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 1, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 1, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 17, 0);
  BP(0);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 4, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 5, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 6, 0);
  CB(CONTEXT_MODEL_RES_SCALE_SIGN_FLAG + 1, 1);
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 1, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 1, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 17, 0);
  BP(1);

  int failures = 0;
  for (size_t i = 0; i < bins.size(); ++i) {
    int got = bins[i].bp ? h.tctx.cabac_decoder.decode_bypass()
                         : h.tctx.cabac_decoder.decode_bit(&h.tctx.ctx_model[bins[i].idx]);
    if (got != bins[i].bit) {
      std::printf("BIN MISMATCH i=%zu idx=%d expected=%d got=%d\n", i, bins[i].idx, bins[i].bit, got);
      if (++failures > 10) break;
    }
  }
  std::printf("scratch3 failures=%d/%zu\n", failures, bins.size());
  return failures ? 1 : 0;
}
