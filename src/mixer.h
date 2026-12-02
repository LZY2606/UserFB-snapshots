#ifndef LIBXMP_MIXER_H
#define LIBXMP_MIXER_H

#include "common.h"

#define C4_PERIOD	428.0

#define SMIX_NUMVOC	128	/* default number of softmixer voices */
#define SMIX_SHIFT	16
#define SMIX_MASK	0xffff

#define FILTER_SHIFT	22
#define ANTICLICK_SHIFT	3

#ifdef LIBXMP_PAULA_SIMULATOR
#include "paula.h"
#endif

struct mixer_voice {
	int chn;		/* channel number */
	int root;		/* */
	int note;		/* */
#define PAN_SURROUND 0x8000
	int pan;		/* */
	int vol;		/* */
	double period;		/* current period */
	double pos;		/* position in sample */
	int pos0;		/* position in sample before mixing */
	int fidx;		/* mixer function index */
	int ins;		/* instrument number */
	int smp;		/* sample number */
	int start;		/* loop start */
	int end;		/* loop end */
	int act;		/* nna info & status of voice */
	int key;		/* key for DCA note check */
	int old_vl;		/* previous volume, left channel */
	int old_vr;		/* previous volume, right channel */
	int sleft;		/* last left sample output, in 32bit */
	int sright;		/* last right sample output, in 32bit */
#define VOICE_RELEASE	(1 << 0)
#define ANTICLICK	(1 << 1)
#define SAMPLE_LOOP	(1 << 2)
#define VOICE_REVERSE	(1 << 3)
#define VOICE_BIDIR	(1 << 4)
#define SAMPLE_QUEUED	(1 << 5)
#define SAMPLE_PAUSED	(1 << 6)
/* Set when the frame-scheduled segmented mixer drives this voice and keeps
 * the interpolation fixed-point phase in tm_pos/tm_frac across read
 * boundaries instead of re-deriving it from vi->pos on every handler call. */
#define VOICE_TM_CONT	(1 << 7)
	int flags;		/* flags */
	void *sptr;		/* sample pointer */

	/* Persistent interpolation phase for the segmented timed mixer:
	 * tm_pos is the handler sample index scaled by the sample channel
	 * count and tm_frac the SMIX_SHIFT fixed-point fraction. */
	int tm_pos;
	int tm_frac;
#ifdef LIBXMP_PAULA_SIMULATOR
	struct paula_state *paula; /* paula simulation state */
#endif

	struct {		/* Protracker queued instrument change */
		int smp;
	} queued;

#ifndef LIBXMP_CORE_DISABLE_IT
	struct {
		int r1;		/* filter variables */
		int r2;
		int l1;
		int l2;
		int a0;
		int b0;
		int b1;
		int cutoff;
		int resonance;
	} filter;
#endif
};

LIBXMP_BEGIN_DECLS

int	libxmp_mixer_on		(struct context_data *, int, int, int);
void	libxmp_mixer_off	(struct context_data *);
void    libxmp_mixer_setvol	(struct context_data *, int, int);
void    libxmp_mixer_seteffect	(struct context_data *, int, int, int);
void    libxmp_mixer_setpan	(struct context_data *, int, int);
int	libxmp_mixer_numvoices	(struct context_data *, int);
void	libxmp_mixer_softmixer	(struct context_data *);
void	libxmp_mixer_reset	(struct context_data *);
void	libxmp_mixer_setpatch	(struct context_data *, int, int, int);
void	libxmp_mixer_queuepatch	(struct context_data *, int, int);
void	libxmp_mixer_voicepos	(struct context_data *, int, double, int);
double	libxmp_mixer_getvoicepos(struct context_data *, int);
void	libxmp_mixer_setnote	(struct context_data *, int, int);
void	libxmp_mixer_setperiod	(struct context_data *, int, double);
void	libxmp_mixer_release	(struct context_data *, int, int);
void	libxmp_mixer_reverse	(struct context_data *, int, int);
int	libxmp_mixer_get_ticksize(int freq, double time_factor, double rrate, int bpm);

/* Frame-scheduled segmented mixer (src/mixer.c).  It renders arbitrary
 * contiguous frame ranges of the current natural tick while carrying
 * fractional phase, loop state, filter history, volume ramps and
 * anti-click decay across read boundaries. */
struct timed_mixer;
struct timed_mixer *libxmp_mixer_timed_new(struct context_data *, int out_chn);
void	libxmp_mixer_timed_free(struct timed_mixer *tm);
/* Start a new natural tick: compute/clear the tick accumulator and arm the
 * per-tick anti-click decays. */
void	libxmp_mixer_timed_begin_tick(struct context_data *, struct timed_mixer *tm);
/* Render n output frames of the current tick into the 16-bit signed
 * interleaved destination (mono or stereo as configured at start). */
int	libxmp_mixer_timed_render(struct context_data *, struct timed_mixer *tm,
				  int n, int16 *dst);
/* Arm the event-onset volume ramp (length = current tick frames / 8) for
 * the voice mapped to module channel chn and reset its phase continuity. */
void	libxmp_mixer_timed_arm_onset(struct context_data *, struct timed_mixer *tm,
				      int chn);
/* Start a persistent anti-click decay for the cut voice voc using its
 * preserved tail samples; length = current tick frames / 8. */
void	libxmp_mixer_timed_cut(struct context_data *, struct timed_mixer *tm, int voc);

LIBXMP_END_DECLS

#endif /* LIBXMP_MIXER_H */
