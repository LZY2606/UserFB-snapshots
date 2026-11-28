/*
 * Frontend fixed-point reference model for the AMR-WB encoder tests.
 *
 * This header is shared by the independent reference implementation
 * (frontend_reference.c) and the regression contract (frontend_contract.c).
 * Everything here is plain C99 with explicitly sized integer arithmetic;
 * no production filter, scaling or basic-op routine is referenced.
 */
#ifndef FRONTEND_REF_H
#define FRONTEND_REF_H

#include <stdint.h>

#define REF_L_FRAME16K 320
#define REF_L_FRAME    256
#define REF_L_FILT16K  15
#define REF_L_FILT     12
#define REF_MEM_DECIM  (2 * REF_L_FILT16K) /* 30 */
#define REF_MEM_HP50   6
#define REF_L_TOTAL    384
#define REF_OLD_SPEECH (REF_L_TOTAL - REF_L_FRAME) /* 128 */
#define REF_Q_MAX      8
#define REF_FRAME_OBS  (REF_L_FRAME + REF_L_FILT)  /* 268 */
#define REF_FRAMES     12

/*
 * Read-only observation of one encoder frame, captured at four frontend
 * stages.  Coordinates are natural input coordinates: 16 kHz samples use
 * the global stream index, 12.8 kHz samples use the position inside the
 * frame's 256+12 vector (0..267).
 */
typedef struct {
    int16_t decim[REF_FRAME_OBS];       /* raw polyphase output, 256 real + 12 preview */
    int16_t hp[REF_FRAME_OBS];          /* HP50 output over the same coordinates */
    int16_t preemph[REF_FRAME_OBS];     /* preemphasised and Q_new scaled output */
    int16_t mem_decim[REF_MEM_DECIM];   /* long-term polyphase memory after the frame */
    int16_t mem_sig_in[REF_MEM_HP50];   /* long-term HP50 memory after the frame */
    int16_t mem_preemph;                /* last *real* HP sample, never a preview one */
    int16_t q_old;                      /* Q_old after the frame */
    int16_t q_max[2];                   /* Q_max history after the frame */
    int16_t q_new;                      /* scaling actually applied this frame */
    int16_t old_speech[REF_OLD_SPEECH]; /* st->old_speech retention interval */
} RefFrameObs;

typedef struct {
    RefFrameObs frame[REF_FRAMES];
    uint8_t bitstream[REF_FRAMES][64];
    int      bitstream_len[REF_FRAMES];
    int      mode[REF_FRAMES];
    int      frames;
} RefTrace;

/* Initialise the reference model to the encoder's reset constants. */
void ref_init(void);

/*
 * Run one complete frontend frame plus the whole production-independent
 * bookkeeping.  speech16k points to 320 16 kHz samples in stream order;
 * preview uses a throwaway copy of the long-term memory and never mutates
 * the persistent state.
 */
void ref_run_frame(const int16_t *speech16k, RefFrameObs *obs);

/* Deterministic 16 kHz test sequence, generated in C only. */
void ref_make_pcm(int16_t pcm[REF_FRAMES][REF_L_FRAME16K]);

/* Exact integer helpers used by the contract tests. */
int16_t ref_scale_sig_value(int16_t x, int exp_);
int16_t ref_round16(int32_t v);
int16_t ref_norm_s16(int16_t v);

#endif
