/********************************************************************
 * Task-local observation registry for tests/residual_reference.c.
 *
 * This is NOT part of the public Theora API and is never installed.
 * The decoder calls the oc_res_obs_* hooks at well-defined points
 * (DC residual before prediction, per-coefficient dequantized values
 * before the transform, reconstructed pixels before loop filtering).
 * The hooks only record observations; they never alter decoder state.
 *
 * The independent expectations in the test are computed from the test's
 * own fragment matrices / reference model; recorded values are used
 * only as the production-side observations to assert against.
 ********************************************************************/
#if !defined(_RESIDUE_OBS_H)
# define _RESIDUE_OBS_H (1)
#include <stddef.h>

#define ROBS_MAX_DC    (8192)
#define ROBS_MAX_BLK   (8192)
#define ROBS_MAX_PIX   (8192)
#define ROBS_MAX_AC    (64)

struct robs_dc_rec {
  const void *state;   /* oc_theora_state* (== th_dec_ctx* prefix) */
  int          pli;
  int          fragi;  /* global fragment index */
  int          refi;
  int          qii;
  int          mcu0;   /* first fragment row of the MCU plane call */
  int          mcu1;   /* one past the last row */
  int          raw;    /* DC token residual before unprediction */
  int          pred;   /* predictor that was applied */
  int          after;  /* reconstructed (unpredicted) DC level */
  int          last[4];/* pred_last[pli] after the update */
};

struct robs_ac_ev {
  unsigned char ci;    /* natural coordinate 0..63 */
  short         val;   /* pre-transform (dequantized) coefficient */
};

struct robs_blk_rec {
  const void *state;
  int          pli;
  int          fragi;
  int          qii;
  int          qti;
  int          dcq;    /* DC quant scale actually used */
  int          last_zzi;
  int          dc;     /* unpredicted DC level (quantized domain) */
  int          nac;
  struct robs_ac_ev ac[ROBS_MAX_AC];
};

struct robs_pix_rec {
  const void *state;
  int          pli;
  int          fragi;
  int          inter;  /* 0 = intra recon, 1 = inter recon, 2 = inter2 */
  unsigned char dst[64]; /* 8x8 block in write/raster order */
  unsigned char src[64]; /* reference block 0 in the same order */
  unsigned char src2[64];/* reference block 1 for bidirectional-ish inter2 */
};

void oc_res_obs_reset(void);

int  oc_res_obs_dc_count(void);
const struct robs_dc_rec *oc_res_obs_dc_get(int i);

int  oc_res_obs_blk_count(void);
const struct robs_blk_rec *oc_res_obs_blk_get(int i);

int  oc_res_obs_pix_count(void);
const struct robs_pix_rec *oc_res_obs_pix_get(int i);

int  oc_res_obs_overflow(void);

/* Hook entry points called from lib/decode.c and lib/state.c. */
void oc_res_obs_dc(const void *_state,int _pli,int _fragi,int _refi,int _qii,
 int _mcu0,int _mcu1,int _raw,int _pred,int _after,const int _last[4]);
void oc_res_obs_ac(const void *_state,int _pli,int _fragi,
 int _ci,short _val);
void oc_res_obs_block(const void *_state,int _pli,int _fragi,int _qii,int _qti,
 int _dcq,int _last_zzi,int _dc);
void oc_res_obs_pixels(const void *_state,int _pli,int _fragi,int _kind,
 const unsigned char *_dst,ptrdiff_t _ystride,
 const unsigned char *_src,ptrdiff_t _sstride,
 const unsigned char *_src2,ptrdiff_t _s2stride);

#endif
