#ifndef L3_MODEL_H
#define L3_MODEL_H
/* Including this oracle header opts the translation unit into the read-only
 * Layer III observation build. Baseline/upstream TUs never include it, so the
 * production decoder is untouched there. */
#ifndef L3_TEST_HOOKS
#define L3_TEST_HOOKS 1
#endif
/*
 * Independent Layer III spectral-path oracle.
 *
 * This model is deliberately separate from the production decoder:
 *  - its own MSB-first bit cursor (never calls production get_bits),
 *  - its own scalefactor field plan (partition/modulus tables live here),
 *  - double precision numerics with explicit pow() quarter-power formulas,
 *  - its own intensity / mid-side stereo processing.
 *
 * The only production data it consumes are the format band-width tables
 * (g_scf_long / g_scf_short / g_scf_mixed), handed in as plain pointers, and
 * read-only observation snapshots captured under L3_TEST_HOOKS. No production
 * bit-reading, scalefactor-decoding or stereo function is ever called.
 */
#include <stdint.h>

#define L3_MAX_BANDS        40
#define L3_GRANULE_SAMPLES  576
#define L3_MAX_PARTITIONS   4

/* One granule/channel description. For pure unit tests this is filled by the
 * test itself; for streamed frames it is filled from a read-only gr_info snapshot. */
typedef struct
{
    int mpeg1;                  /* 1 = MPEG-1, 0 = MPEG-2/2.5 (LSF) */
    int channels;               /* 1 mono, 2 stereo */
    int i_stereo;               /* header intensity-stereo flag */
    int ms_stereo;              /* header mid-side flag */
    int n_long, n_short;        /* band counts (mixed keeps both non-zero) */
    int scfsi;                  /* 4-bit SCFSI nibble for this granule/channel */
    int scalefac_compress;
    int global_gain;
    int scalefac_scale;
    int preflag;
    int subblock_gain[3];
    int ch;                     /* channel index (0 left/only, 1 right) */
} l3_gr_cfg;

/* Record of a single scalefactor partition field, so bit positions are traceable. */
typedef struct
{
    int start_bit;              /* cursor bit position of the first scalefactor */
    int width;                  /* bits per scalefactor; 0 => implicit zero field */
    int reused;                 /* 1 => SCFSI reuse, nothing read from the stream */
    int count;                  /* bands in the partition */
    int values[18];             /* integer scalefactors as stored */
    int reserved[18];           /* 1 where the all-ones reserved marker was seen */
} l3_field_rec;

typedef struct
{
    int nbands;
    int end_bit;                /* cursor position after every scalefactor field */
    int base_iscf[L3_MAX_BANDS];   /* stored integers before preflag/subblock gain */
    int iscf[L3_MAX_BANDS];         /* integers actually fed to the gain formula */
    int ist_marker[L3_MAX_BANDS];  /* 1 => reserved intensity marker (production -1) */
    double scf[L3_MAX_BANDS];      /* dequantized scale, pow() quarter power */
    l3_field_rec fields[L3_MAX_PARTITIONS];
    int nfields;
} l3_scale_result;

/* Independent MSB-first bit cursor. */
typedef struct
{
    const uint8_t *buf;
    int bytes;
    int bit;                    /* absolute bit position, MSB first */
} l3_cursor;

void l3_cursor_init(l3_cursor *c, const uint8_t *buf, int bytes, int start_bit);
unsigned l3_cursor_read(l3_cursor *c, int n);
int l3_cursor_pos(const l3_cursor *c);

/* Field plan: returns the number of readable partitions and fills widths/counts. */
int l3_plan_partitions(const l3_gr_cfg *cfg, int scf_size[L3_MAX_PARTITIONS],
                       int part_count[L3_MAX_PARTITIONS]);

/* Parse scalefactors with the independent cursor. prev (may be NULL) supplies
 * granule-0 stored integers for SCFSI reuse. sfb_widths is the production band
 * table passed in as read-only format data. */
void l3_parse_scalefactors(l3_cursor *c, const l3_gr_cfg *cfg,
                           const uint8_t *sfb_widths,
                           const l3_scale_result *prev, l3_scale_result *out);

/* Dequantized scale for one band from first principles (double, pow()). */
double l3_band_scale(const l3_gr_cfg *cfg, int iscf_value);

/* Independent intensity / mid-side stereo.
 * huff[ch][i] are the observed integer Huffman magnitudes (sign included);
 * scales[ch] are the independently computed dequantized scales; sfb_widths is
 * the format band table. Writes double L/R spectra (576 each). */
void l3_apply_stereo(const l3_gr_cfg *cfg, const int huff[2][L3_GRANULE_SAMPLES],
                     const l3_scale_result scales[2], const uint8_t *sfb_widths,
                     double left[L3_GRANULE_SAMPLES], double right[L3_GRANULE_SAMPLES],
                     int last_band[3]);

/* Floating point comparison mandated by the task. */
int l3_close(double expected, double actual);

/* Read-only observation hooks used by production under L3_TEST_HOOKS. */
#ifdef L3_TEST_HOOKS
#define L3_OBS_MAX_SNAPS 4
typedef struct
{
    int granule, ch, nbands, n_long, n_short;
    int start_bit, end_bit;
    int scalefac_compress, global_gain, scalefac_scale, preflag, scfsi;
    int subblock_gain[3];
    uint8_t iscf[L3_MAX_BANDS];
    int8_t ist[L3_MAX_BANDS];
    float scf[L3_MAX_BANDS];
    uint8_t sfb[L3_MAX_BANDS];
    const uint8_t *maindata;
    int maindata_bytes;
    /* any legal assembled main data: 511 reservoir + 2304 frame payload bytes */
    uint8_t maindata_copy[511 + 2304];
    int huff[L3_GRANULE_SAMPLES];
} l3_obs_snap;

void l3_obs_frame_begin(const uint8_t *hdr, int frame_bytes);
void l3_obs_granule(int granule, int nch);
void l3_obs_channel(int ch);
void l3_obs_scalefactors(int ch, const void *gr, const uint8_t *iscf,
                         const uint8_t *ist_pos, const float *scf, int nbands,
                         const uint8_t *sfb_widths,
                         const uint8_t *maindata, int maindata_bytes,
                         int start_bit, int end_bit);
void l3_obs_huff_begin(int ch, const float *base);
void l3_obs_huff_val(const float *at, int signed_magnitude);
void l3_obs_post_stereo(const float *grbuf, int nch, int nbands, const uint8_t *sfb_widths);
#define L3_HOOK_FRAME_BEGIN(h, n)      l3_obs_frame_begin((h), (n))
#define L3_HOOK_GRANULE(g, n)          l3_obs_granule((g), (n))
#define L3_HOOK_CHANNEL(c)             l3_obs_channel((c))
#define L3_HOOK_SCALEFACTORS(...)      l3_obs_scalefactors(__VA_ARGS__)
#define L3_HOOK_HUFF_BEGIN(c, p)       l3_obs_huff_begin((c), (p))
#define L3_HOOK_HUFF_VAL(p, m)         l3_obs_huff_val((p), (m))
#define L3_HOOK_POST_STEREO(...)       l3_obs_post_stereo(__VA_ARGS__)

int l3_obs_snap_count(void);
const l3_obs_snap *l3_obs_get_snap(int idx);
const uint8_t *l3_obs_hdr(void);
int l3_obs_frame_bytes(void);
int l3_obs_post(int granule, float out[2][L3_GRANULE_SAMPLES], int *nch, int *nbands,
                uint8_t sfb[L3_MAX_BANDS]);
#else
#define L3_HOOK_FRAME_BEGIN(h, n)      ((void)0)
#define L3_HOOK_GRANULE(g, n)          ((void)0)
#define L3_HOOK_CHANNEL(c)             ((void)0)
#define L3_HOOK_SCALEFACTORS(...)      ((void)0)
#define L3_HOOK_HUFF_BEGIN(c, p)       ((void)0)
#define L3_HOOK_HUFF_VAL(p, m)         ((void)0)
#define L3_HOOK_POST_STEREO(...)       ((void)0)
#endif

#endif /* L3_MODEL_H */
