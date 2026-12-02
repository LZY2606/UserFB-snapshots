/*
 * l3_model.h - independent Layer III spectral reference model.
 *
 * This model is written from the MPEG-1/2 Layer III specification text rather
 * than from minimp3 internals: it owns its MSB-first bit cursor, its own
 * scalefactor field plan and its own double precision arithmetic. It never
 * calls the production bit reader (get_bits), scalefactor decoder
 * (L3_read_scalefactors / L3_decode_scalefactors) or stereo processing
 * (L3_intensity_stereo / L3_stereo_process / L3_midside_stereo). Only the
 * format band-width tables (the sfb tables) and the plain format constants are
 * reused, because those describe the wire format, not an implementation
 * choice.
 *
 * The model covers the part of the spectral path that the upcoming refactor
 * will touch: side-info parsing, scalefactor partition planning (SCFSI reuse
 * for MPEG-1, the mod/remainder compression tables for MPEG-2/2.5), the
 * quarter-power dequantization gain and joint-stereo (intensity + mid/side).
 * Huffman coefficient decoding is intentionally not reimplemented: real
 * streams are verified against production observations captured through
 * read-only probes (see l3_contract.c), so no production output is ever fed
 * back in as an *expected* value.
 */
#ifndef L3_MODEL_H
#define L3_MODEL_H

#include <stdint.h>

#define L3M_SFB_LONG        22      /* MPEG-1 long window scalefactor bands  */
#define L3M_SFB_SHORT       39      /* pure short window scalefactor bands   */
#define L3M_SFB_MAX         40      /* mixed tables index up to 39 + tail    */
#define L3M_GRANULES        2
#define L3M_CHANNELS        2
#define L3M_BANDS           576     /* spectral coefficients per granule     */

/* Format selector shared by the model and the synthetic frame builder. */
typedef enum
{
    L3M_MPEG1 = 0,                  /* 1152 samples/frame, 2 granules        */
    L3M_MPEG2 = 1,                  /* 576 samples/frame, 1 granule          */
    L3M_MPEG25 = 2
} l3m_format_t;

/* One channel's decoded scalefactor plan (all values are integers as they
 * exist on the wire / after the deterministic integer adjustments). */
typedef struct
{
    int      scf_size[4];          /* bit width of each of the 4 partitions  */
    int      scf_count[4];         /* band count of each partition           */
    int      field_start;          /* bit position of the scalefactor field  */
    int      field_end;            /* bit position just past the field       */
    int      part_start[4];        /* first bit of each partition field      */
    int      part_end[4];          /* one past the last bit                  */
    int      part_reused[4];       /* partition copied from granule 0 (SCFSI)*/
    int      part_zero[4];         /* partition forced to zero (width 0)     */
    int      is_intensity;         /* right channel of an LSF intensity frame*/
    int      sentinel_band;        /* first band whose wire value is all-ones,
                                     or -1 if none                           */
    int      ist[L3M_SFB_MAX];     /* intensity positions: raw value or -1
                                     for the LSF all-ones reserved identity  */
    int      raw[L3M_SFB_MAX];     /* wire scalefactors (all-ones kept)      */
    int      effective[L3M_SFB_MAX];/* post subblock-gain / preflag integers */
    int      nbands;               /* long+short bands actually present      */
} l3m_plan_t;

/* Stereo mode for a frame. */
typedef enum
{
    L3M_STEREO_DUAL = 0,           /* no joint stereo                        */
    L3M_STEREO_MS   = 1,           /* mid/side only                          */
    L3M_STEREO_I    = 2,           /* intensity only                         */
    L3M_STEREO_MS_I = 3            /* mid/side + intensity                   */
} l3m_stereo_t;

/* Fully parsed side information of one frame (both granules/channels). The
 * positions are measured from the first bit after the frame header, matching
 * the production bs_t position (no CRC word is used by the tests). */
typedef struct
{
    l3m_format_t format;
    int          mpeg1;
    int          lsf;              /* low sample rate: MPEG-2/2.5             */
    int          nch;
    int          sr_idx;           /* 0..2 raw sample-rate index              */
    int          my_sr_idx;        /* 0..8 production-style extended index    */
    int          ngran;
    l3m_stereo_t stereo;
    int          main_data_begin;
    int          scfsi_bits;       /* raw SCFSI bits from the side info       */
    int          side_info_end;    /* bit position where main data starts     */

    struct
    {
        int part_23_length;
        int big_values;
        int global_gain;
        int scalefac_compress;
        int block_type;
        int mixed_block_flag;
        int table_select[3];
        int region_count[3];
        int subblock_gain[3];
        int preflag;
        int scalefac_scale;
        int count1_table;
        int scfsi;                /* 4-bit per-channel SCFSI for this granule */
        int has_window;
    } gr[L3M_GRANULES][L3M_CHANNELS];
} l3m_sideinfo_t;

/* Independent MSB-first bit cursor. */
typedef struct
{
    const uint8_t *data;
    int            pos;            /* bit position, MSB of byte 0 is bit 0    */
    int            limit;          /* bits available                          */
} l3m_bits_t;

void l3m_bits_init(l3m_bits_t *bs, const uint8_t *data, int nbytes);
unsigned l3m_get(l3m_bits_t *bs, int n);
int l3m_bits_pos(const l3m_bits_t *bs);

/* Parse side information exactly as laid out on the wire. scfsi_word is the
 * raw SCFSI field (MPEG-1 only); returns main_data_begin. */
int l3m_parse_sideinfo(l3m_sideinfo_t *si, l3m_bits_t *bs, l3m_format_t format,
                       int nch, int sr_idx, l3m_stereo_t stereo);

/* Build the scalefactor field plan for one granule/channel and consume the
 * scalefactor bits with the independent cursor. scfsi_prev_raw carries the
 * granule-0 *wire* integers (SCFSI reuse happens before the per-granule
 * preflag/subblock-gain adjustments, exactly as the spec requires). */
void l3m_plan_scalefactors(l3m_plan_t *plan, const l3m_sideinfo_t *si,
                           int gran, int ch, l3m_bits_t *bs,
                           const int *scfsi_prev_raw);

/* Quarter-power dequantization scale for one band, computed in double:
 *   gain = 2^(0.25 * (global_gain - 210 - 4 - 2*ms - effective*2^scalefac_scale))
 * (the -4 term is the BITS_DEQUANTIZER_OUT convention and the -2 term applies
 * to mid/side stereo only). */
double l3m_band_gain(const l3m_sideinfo_t *si, int gran, int ch, int band,
                     int effective_scf);

/* Independent joint-stereo application on one granule's 2x576 spectral
 * coefficients (frequency order, before reorder). The intensity region is
 * determined locally from the last band containing a non-zero coefficient in
 * the right channel, including the implicit top-band inheritance. */
void l3m_apply_stereo(const l3m_sideinfo_t *si, int gran,
                      const l3m_plan_t *plan_r,
                      const double left_in[L3M_BANDS],
                      const double right_in[L3M_BANDS],
                      double left_out[L3M_BANDS],
                      double right_out[L3M_BANDS]);

/* Finite check and the required relative tolerance 3e-6*(1+|expected|). */
int l3m_finite(double x);
int l3m_close(double expected, double actual);

/* Format band-width tables copied from the wire-format definitions (the only
 * production data the model reuses). Rows are indexed by the extended sample
 * rate index (HDR_GET_MY_SAMPLE_RATE adjusted as the production parser does). */
extern const uint8_t l3m_scf_long[8][23];
extern const uint8_t l3m_scf_short[8][40];
extern const uint8_t l3m_scf_mixed[8][40];

/* ----------------------------------------------------------------------- */
/* Synthetic continuous frame generation (C + libc only, no filter bank).  */
/* ----------------------------------------------------------------------- */

/* Per-granule/per-channel scalefactor carrier: the wire values the builder
 * writes into the scalefactor fields. Values above 0x7f mark "don't care"
 * positions (zero-width partitions); short-window entries follow the 39-band
 * short layout. */
#define L3M_MAX_FRAME_BYTES   2048
#define L3M_MAX_STREAM_BYTES  (L3M_MAX_FRAME_BYTES*4)

typedef struct
{
    int global_gain;
    int scalefac_compress;
    int preflag;                  /* MPEG-1 explicit flag                     */
    int scalefac_scale;
    int scfsi;                    /* 4 SCFSI bits for this channel (MPEG-1)   */
    int big_values;               /* kept 0 in every generated frame          */
    int subblock_gain[3];         /* short windows only                       */
    int block_type;               /* 0 = long, 2 = pure short                 */
    int mixed_block_flag;
    int table_select[3];          /* kept 0 in every generated frame          */
    int scf[L3M_SFB_MAX];         /* desired wire scalefactors                */
} l3m_gr_carrier_t;

typedef struct
{
    l3m_format_t      format;
    int               nch;
    int               sr_idx;     /* raw 0..2 index in the header             */
    l3m_stereo_t      stereo;
    int               bitrate_idx;/* header bitrate index (1..14)             */
    int               main_data_begin;
    l3m_gr_carrier_t  gr[L3M_GRANULES][L3M_CHANNELS];
} l3m_frame_spec_t;

/* MSB-first writer used by the builder and by unit-level field tests. */
typedef struct
{
    uint8_t *data;
    int      pos;
    int      limit;
} l3m_writer_t;

void l3m_writer_init(l3m_writer_t *w, uint8_t *data, int nbytes);
void l3m_put(l3m_writer_t *w, unsigned value, int n);
int  l3m_writer_pos(const l3m_writer_t *w);

/* Build one complete frame (header + side info + main data), returning its
 * size in bytes. The header bitrate index must match frame_bytes so the
 * production sync walker accepts the stream. */
int l3m_build_frame(const l3m_frame_spec_t *spec, uint8_t *out);

/* Number of bytes a frame occupies on the wire for the given format. */
int l3m_frame_size(l3m_format_t format, int bitrate_idx, int sr_idx, int padding);

/* Sample rate in Hz for a format/raw sample-rate index pair. */
int l3m_sample_rate(l3m_format_t format, int sr_idx);

/* Bit width of the fixed count1 huffman payload the builder emits. */
int l3m_huffman_bits(void);

/* Geometry produced by a planning pass: per-channel plans, part_23_lengths
 * and total main-data bit count. Exposed so the stream assembler can place
 * main data across the physical frame boundary. */
typedef struct
{
    l3m_plan_t plan[L3M_GRANULES][L3M_CHANNELS];
    int        part23[L3M_GRANULES][L3M_CHANNELS];
    int        main_bits;
} l3m_geometry_t;

void l3m_compute_geometry(const l3m_frame_spec_t *spec, l3m_geometry_t *geo);

/* Populate a sideinfo descriptor from a frame spec (granule 0 SCFSI forced
 * to 0, since nothing exists to reuse yet). */
void l3m_sideinfo_from_spec(l3m_sideinfo_t *si, const l3m_frame_spec_t *spec);

/* Emit one channel's scalefactor field from a planned geometry (reused and
 * zero-width partitions write nothing) followed by the fixed huffman
 * payload. Used by the reservoir stream assembler to place main data at
 * arbitrary physical byte locations. */
void l3m_emit_maindata_channel(l3m_writer_t *w, const l3m_plan_t *plan,
                               const int *carrier_scf);

/* ----------------------------------------------------------------------- */
/* Read-only production observation points.                                */
/* ----------------------------------------------------------------------- */

/* One granule/channel snapshot taken inside the production decoder. The bit
 * positions are production bs_t positions; spectra are captured after stereo
 * processing and before reorder, in frequency order. */
typedef struct
{
    int          frame;
    int          gran;
    int          ch;
    int          field_start;
    int          field_end;
    int          part_start[4];
    int          part_end[4];
    int          part_reused[4];
    int          part_zero[4];
    int          scf_size[4];
    int          scf_count[4];
    int          nbands;
    int          ist[L3M_SFB_MAX];
    int          scf_int[L3M_SFB_MAX];   /* integer scalefactors observed    */
    double       scf_gain[L3M_SFB_MAX];  /* production dequantization scales */
    double       pre_left[L3M_BANDS];    /* dequantized, before stereo       */
    double       pre_right[L3M_BANDS];
    double       spectrum[2*L3M_BANDS];  /* post-stereo, pre-reorder         */
    int          has_spectrum;
} l3m_obs_t;

#define L3M_MAX_OBS  64

/* Probe ring, populated only when L3_CONTRACT_PROBES is defined while
 * compiling minimp3.h. All accessors are read-only from the test's point of
 * view. */
typedef struct
{
    l3m_obs_t item[L3M_MAX_OBS];
    int       count;
    int       overflow;
} l3m_probe_log_t;

void l3m_probe_reset(void);
const l3m_probe_log_t *l3m_probe_log(void);

/* Hooks invoked from the instrumented minimp3.h (L3_CONTRACT_PROBES). The
 * header re-declares these prototypes itself; keeping them in one place here
 * documents the observation contract. All hooks are read-only with respect to
 * decoder state: they copy values into the probe log, nothing more. */
void l3m_probe_frame_begin(void);
void l3m_probe_set_context(int gran, int ch);
void l3m_probe_field_bounds(int start, int end);
void l3m_probe_part(int idx, int count, int size, int reused, int zero_width,
                    int start, int end_pos);
void l3m_probe_scales(int nbands, const int *ist, const int *iscf,
                      const double *gain);
/* Production spectral lines are floats; the probe converts to double at the
 * observation boundary so the independent model never sees float arithmetic. */
void l3m_probe_spectrum(const float *left, const float *right,
                        int after_stereo);

#endif /* L3_MODEL_H */
