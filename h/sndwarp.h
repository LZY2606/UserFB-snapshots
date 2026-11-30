typedef struct sp_sndwarp_warpsection sp_sndwarp_warpsection;
typedef struct sp_sndwarp_region_grain sp_sndwarp_region_grain;
typedef struct sp_sndwarp_region_event sp_sndwarp_region_event;

typedef struct {
    SPFLOAT r1, r2, amp, timewarp, resample, begin,
        wsize, randw, overlap, timemode;
    sp_ftbl *ft_win, *ft_samp;
    int32_t maxFr, prFlg, flen, sampflen, nsections;
    int32_t chans, *frPtr;
    sp_sndwarp_warpsection *exp;
    sp_auxdata auxch;
    int16_t   ampcode, timewarpcode, resamplecode;
    /* selection (region) mode: normalized grains over a half-open
     * sample range, scheduled against an absolute output clock */
    int32_t reg_start, reg_end;
    int64_t reg_clock;
    int32_t reg_ngrains;
    sp_sndwarp_region_grain *reg_grains;
    sp_auxdata reg_grain_aux;
    int32_t reg_nevents, reg_maxevents;
    sp_sndwarp_region_event *reg_events;
    sp_auxdata reg_event_aux;
} sp_sndwarp;

int sp_sndwarp_create(sp_sndwarp **p);
int sp_sndwarp_destroy(sp_sndwarp **p);
int sp_sndwarp_init(sp_data *sp, sp_sndwarp *p,
                    sp_ftbl *ft_samp, sp_ftbl *ft_win,
                    int32_t maxoverlap);
int sp_sndwarp_compute(sp_data *sp, sp_sndwarp *p, SPFLOAT *in, SPFLOAT *out);

/* Selection mode. The selection is a half-open integer sample range
 * [start, end) into ft_samp; changing it never restarts live grains. */
void sp_sndwarp_region_select(sp_sndwarp *p, int32_t start, int32_t end);
/* Schedule a new grain to start at absolute output sample "when",
 * reading from fractional position "pos" with signed per-sample "step".
 * Only queues the event; no audio state is reset. */
int sp_sndwarp_region_launch(sp_data *sp, sp_sndwarp *p,
                             int64_t when, SPFLOAT pos, SPFLOAT step);
/* Render nframes of selection-mode audio. "out" is the weight-normalized
 * signal, "coverage" the sum of valid window weights (both zero when
 * nothing covers a frame). May be called with any block size. */
int sp_sndwarp_region_compute(sp_data *sp, sp_sndwarp *p,
                              SPFLOAT *out, SPFLOAT *coverage,
                              uint32_t nframes);
