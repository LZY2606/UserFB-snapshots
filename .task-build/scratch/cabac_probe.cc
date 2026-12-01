// Direct CABAC round-trip probe for the spec-A bin plan, isolating the
// arithmetic engine + our context-index plan from read_transform_unit.
#include <cstdio>
#include <vector>
#include <cstdint>
#include <cstring>
#include "libde265/cabac.h"
#include "libde265/contextmodel.h"

static std::vector<uint8_t> unescape_ep(const uint8_t* d, size_t n) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < n; ++i) {
    if (i + 2 < n && d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 3) {
      out.push_back(0); out.push_back(0); i += 2;
    } else out.push_back(d[i]);
  }
  return out;
}

struct Bin { int idx; int bit; bool bypass; };

int main() {
  const int initType = 1, QPY = 26;

  // Build the exact spec-A bin list (4x4 writer indices).
  std::vector<Bin> bins;
  auto CB = [&](int idx, int bit){ bins.push_back({idx,bit,false}); };
  auto BP = [&](int bit){ bins.push_back({-1,bit,true}); };

  CB(CONTEXT_MODEL_CU_QP_DELTA_ABS + 0, 0);
  // luma 4x4
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 0, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 0, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 0, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 0, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 1, 0);
  BP(0);
  // Cb scale +1
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 0, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 1, 0);
  CB(CONTEXT_MODEL_RES_SCALE_SIGN_FLAG + 0, 0);
  // Cb residual
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 1, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 1, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 17, 0);
  BP(0);
  // Cr scale -2
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 4, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 5, 1);
  CB(CONTEXT_MODEL_LOG2_RES_SCALE_ABS_PLUS1 + 6, 0);
  CB(CONTEXT_MODEL_RES_SCALE_SIGN_FLAG + 1, 1);
  // Cr residual
  CB(CONTEXT_MODEL_TRANSFORM_SKIP_FLAG + 1, 1);
  CB(CONTEXT_MODEL_RDPCM_FLAG + 1, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_X_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_LAST_SIGNIFICANT_COEFFICIENT_Y_PREFIX + 15, 0);
  CB(CONTEXT_MODEL_COEFF_ABS_LEVEL_GREATER1_FLAG + 17, 0);
  BP(1);

  context_model_table enc_models; enc_models.init(initType, QPY);
  CABAC_encoder_bitstream enc;
  enc.set_context_models(&enc_models);
  for (auto& b : bins) {
    if (b.bypass) enc.write_CABAC_bypass(b.bit);
    else enc.write_CABAC_bit(b.idx, b.bit);
  }
  enc.write_CABAC_term_bit(1);
  enc.flush_CABAC();
  enc.add_trailing_bits();
  enc.flush_VLC();
  std::vector<uint8_t> raw = unescape_ep(enc.data(), enc.size());
  std::printf("raw(%zu):", raw.size());
  for (uint8_t b : raw) std::printf(" %02x", b);
  std::printf("\n");

  context_model_table dec_models; dec_models.init(initType, QPY);
  CABAC_decoder dec;
  dec.init(raw.data(), (int)raw.size());
  dec.init_CABAC();
  int failures = 0;
  for (size_t i = 0; i < bins.size(); ++i) {
    int got;
    if (bins[i].bypass) got = dec.decode_bypass();
    else got = dec.decode_bit(&dec_models[bins[i].idx]);
    if (got != bins[i].bit) {
      std::printf("BIN MISMATCH i=%zu idx=%d expected=%d got=%d\n",
                  i, bins[i].idx, bins[i].bit, got);
      if (++failures > 10) break;
    }
  }
  std::printf("probe done failures=%d / %zu bins\n", failures, bins.size());
  return failures ? 1 : 0;
}
