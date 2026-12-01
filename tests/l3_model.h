#ifndef L3_MODEL_H
#define L3_MODEL_H

/* Enable the read-only observation points in minimp3.h. This header is
   force-included into every test translation unit by task_support/core.sh,
   so the macro is visible before minimp3.h is processed. Normal builds never
   see this header and are therefore bit-identical to before. */
#ifndef MINIMP3_L3_CONTRACT
#define MINIMP3_L3_CONTRACT 1
#endif

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* MPEG versions as encoded by the header bits */
#define L3M_MPEG1  1
#define L3M_MPEG2  2
#define L3M_MPEG25 3

/* block types (mixed blocks are out of scope for this contract) */
#define L3M_LONG  0
#define L3M_SHORT 2

/* scalefactor read event kinds (mirror L3C_EV_* in minimp3.h) */
#define L3M_EV_READ  0
#define L3M_EV_REUSE 1
#define L3M_EV_ZERO  2

#define L3M_LOGICAL_MAX 2700

typedef struct
{
    int big_values;
    int global_gain;
    int scalefac_compress;
    int block_type;          /* L3M_LONG or L3M_SHORT */
    int table_select[3];
    int region_count[2];     /* long blocks only */
    int subblock_gain[3];    /* short blocks only */
    int preflag;             /* MPEG-1 only (MPEG-2 derives it from compress) */
    int scalefac_scale;
    int count1_table;
    uint8_t scf[40];         /* fresh scalefactor values to emit, partition order */
    int8_t coef[576];        /* spectral content: -1, 0 or +1 per coefficient */
    int part_23;             /* out: computed by the builder */
} l3m_gr_t;

typedef struct
{
    int version;             /* L3M_MPEG1 / L3M_MPEG2 / L3M_MPEG25 */
    int bitrate_index;       /* 1..14 */
    int sr_field;            /* 0..2, the header sample-rate field */
    int padding;             /* 0/1 */
    int mode;                /* 0 stereo, 1 joint stereo (mono out of scope) */
    int mode_ext;            /* bit1: ms_stereo, bit0: intensity_stereo */
    int main_data_begin;     /* bytes borrowed from the previous frame's tail */
    int private_bits;
    int scfsi_ch[2];         /* MPEG-1 only: per-channel 4-bit scfsi field */
    l3m_gr_t gr[2][2];       /* [granule][channel]; MPEG-2/2.5 use granule 0 */
} l3m_frame_t;

typedef struct
{
    int igr, ch, kind;       /* kind: L3M_EV_READ/REUSE/ZERO */
    long pos;                /* logical maindata bit position (READ) or partition (REUSE/ZERO) */
    int nbits;               /* bit width (READ) or scalefactor count */
    int value;               /* read value (READ only) */
} l3m_ev_t;

typedef struct
{
    uint8_t iscf[40];        /* raw integer scales after reuse/zero rules */
    uint8_t ist[40];         /* intensity positions incl. reserved identity (255) */
    double scf[40];          /* dequantized scales, quarter-power pow formula */
    int nbands;
    int iscf_n;              /* number of valid iscf entries for comparison */
    double coef[576];        /* post-stereo, pre-reorder spectrum */
} l3m_ch_model_t;

typedef struct
{
    l3m_ev_t ev[256];
    int n_ev;
    int n_gr, n_ch;
    l3m_ch_model_t gc[2][2];
} l3m_model_t;

/* independent MSB-first bit cursor */
uint32_t l3m_get_bits(const uint8_t *buf, long *pos, int n);
void l3m_put_bits(uint8_t *buf, long *pos, uint32_t v, int n);

/* format constants: scalefactor band widths (the only shared tables) */
extern const uint8_t l3m_scf_long[8][23];
extern const uint8_t l3m_scf_short[8][40];

/* frame metrics, mirroring the header arithmetic */
int l3m_ngranules(const l3m_frame_t *f);
int l3m_nchannels(const l3m_frame_t *f);
int l3m_bitrate_kbps(const l3m_frame_t *f);
int l3m_sample_rate_hz(const l3m_frame_t *f);
int l3m_frame_bytes(const l3m_frame_t *f);      /* incl. header and padding */
int l3m_side_info_bits(const l3m_frame_t *f);

/* scalefactor band table and partition plan for one granule/channel */
const uint8_t *l3m_sfbtab(const l3m_frame_t *f, int igr, int ch, int *n_long, int *n_short);
void l3m_scf_plan(const l3m_frame_t *f, int igr, int ch, int size[4], int count[4]);

/* Emit the logical maindata of a frame (scalefactors + huffman), filling
   gr->part_23. Returns logical byte count or a negative error. */
int l3m_emit_maindata(l3m_frame_t *f, uint8_t *logical, int cap);

/* Assemble one physical frame: header + side info + maindata area. The area
   holds own logical bytes (skipping the borrowed prefix), then garbage, then
   the lend prefix of the next frame's logical maindata. Returns frame bytes
   or a negative error. */
int l3m_build_frame(l3m_frame_t *f, const uint8_t *logical, int logical_bytes,
                    const uint8_t *lend, int lend_len, uint8_t *out, int cap);

/* Build a continuous stream, wiring the bit reservoir: frame i borrows
   frames[i].main_data_begin bytes from frame i-1's tail. logical must hold
   n*L3M_LOGICAL_MAX bytes; logical_len receives per-frame logical sizes.
   Returns total stream bytes or a negative error. */
int l3m_build_stream(l3m_frame_t *frames, int n, uint8_t *out, int cap,
                     uint8_t *logical, int *logical_len);

/* Independent model: run the frame plan over its logical maindata and compute
   expected read events, integer scales, reserved-value identities, dequantized
   scales and the post-stereo/pre-reorder spectrum. Requires part_23 to have
   been filled by l3m_emit_maindata/l3m_build_stream. */
void l3m_model_frame(const l3m_frame_t *f, const uint8_t *logical, l3m_model_t *m);

#ifdef __cplusplus
}
#endif
#endif /* L3_MODEL_H */
