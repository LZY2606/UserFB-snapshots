/*
 * player-timed.c -- Host usage example for the frame-scheduled timed player.
 *
 * This file is in the public domain.
 *
 * This example shows how a host (a game audio engine, a tracker editor or a
 * render-to-file tool) drives xmp_start_timed_player() /
 * xmp_schedule_event() / xmp_play_timed_buffer() / xmp_get_timed_position()
 * to place note-on, key-off and key-cut events at exact output sample
 * frames inside tracker ticks.
 *
 * The timed player keeps the song's own tick clock (rows, effects and
 * envelopes advance only at the natural tick boundaries); external events
 * are applied at the requested sample frame, so a host that has just read a
 * few samples can still schedule an event at the current delivery position
 * and have it take effect before the next sample.
 *
 * The example renders 16-bit signed stereo (or mono with --mono) raw PCM
 * to standard output (or to the file given as the second argument).  It does
 * not use a sound card.
 *
 * Build against libxmp (see examples/Makefile):
 *   cc -std=c99 -I../include player-timed.c -o player-timed -lxmp -lm
 *
 * Usage:
 *   player-timed <module> [raw.pcm] [seconds] [--mono]
 */

#include <xmp.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK_FRAMES	1024	/* host read granularity, arbitrary */
#define RATE		48000

static int write_all(FILE *f, const void *buf, size_t bytes)
{
	return fwrite(buf, 1, bytes, f) == bytes ? 0 : 1;
}

/* Build a constrained external event exactly as xmp_schedule_event()
 * accepts it: no effect fields and _flag zero. */
static struct xmp_event make_note(int note, int ins, int vol)
{
	struct xmp_event e;
	memset(&e, 0, sizeof(e));
	e.note = (unsigned char)note;	/* 1..120 */
	e.ins = (unsigned char)ins;	/* 1-based instrument number */
	e.vol = (unsigned char)vol;	/* 0..65, same meaning as the volume column */
	return e;
}

static struct xmp_event make_keyoff(void)
{
	struct xmp_event e;
	memset(&e, 0, sizeof(e));
	e.note = XMP_KEY_OFF;	/* 0x81 */
	return e;
}

static struct xmp_event make_keycut(void)
{
	struct xmp_event e;
	memset(&e, 0, sizeof(e));
	e.note = XMP_KEY_CUT;	/* 0x82 */
	return e;
}

int main(int argc, char **argv)
{
	const char *module_path;
	const char *out_path = NULL;
	double seconds = 3.0;
	int mono = 0;
	int argi;
	xmp_context ctx;
	FILE *out = stdout;
	int format = 0;			/* 0 = 16-bit signed stereo */
	int out_chn = 2;
	short chunk[CHUNK_FRAMES * 2];
	unsigned long long total_frames;
	unsigned long long rendered = 0;
	unsigned long long schedule_horizon;
	int rc;

	if (argc < 2) {
		fprintf(stderr,
			"usage: %s <module> [raw.pcm] [seconds] [--mono]\n",
			argv[0]);
		return 2;
	}

	module_path = argv[1];
	for (argi = 2; argi < argc; argi++) {
		if (strcmp(argv[argi], "--mono") == 0) {
			mono = 1;
		} else if (out_path == NULL) {
			out_path = argv[argi];
		} else {
			seconds = atof(argv[argi]);
		}
	}

	if (mono) {
		format = XMP_FORMAT_MONO;	/* 16-bit signed mono */
		out_chn = 1;
	}
	total_frames = (unsigned long long)(seconds * RATE);
	schedule_horizon = total_frames;

	if (out_path != NULL) {
		out = fopen(out_path, "wb");
		if (out == NULL) {
			perror("fopen output");
			return 1;
		}
	}

	ctx = xmp_create_context();
	if (ctx == NULL) {
		fprintf(stderr, "xmp_create_context failed\n");
		return 1;
	}

	if (xmp_load_module(ctx, module_path) != 0) {
		fprintf(stderr, "cannot load module: %s\n", module_path);
		xmp_free_context(ctx);
		return 1;
	}

	/* The timed path only accepts XM/IT modules with the ordinary C
	 * software mixer and 16-bit signed mono/stereo output. */
	rc = xmp_start_timed_player(ctx, RATE, format);
	if (rc != 0) {
		fprintf(stderr,
			"xmp_start_timed_player failed: %d (only XM/IT, "
			"16-bit signed mono/stereo are supported)\n", rc);
		xmp_release_module(ctx);
		xmp_free_context(ctx);
		if (out != stdout)
			fclose(out);
		return 1;
	}

	/* Interpolation may be changed after start and before the first read. */
	xmp_set_player(ctx, XMP_PLAYER_INTERP, XMP_INTERP_LINEAR);

	/*
	 * Schedule the demonstration events at absolute sample frames.  The
	 * queue is sorted by (at, submission order); out-of-order submission
	 * and several events on the same channel/time are allowed (up to 1024
	 * pending).  Events at the current delivered position are applied
	 * before the first sample of the next read.
	 *
	 * A real host would usually schedule events from its game logic at
	 * the current xmp_get_timed_position() instead of pre-allocating
	 * absolute times; both styles are supported.
	 */
	{
		struct xmp_event note = make_note(60, 1, 64); /* C-4, ins 1, vol 64 */
		struct xmp_event off = make_keyoff();
		struct xmp_event cut = make_keycut();

		/* A note at frame 0 on module channel 0. */
		if (xmp_schedule_event(ctx, 0, 0, &note) != 0)
			fprintf(stderr, "schedule note@0 failed\n");

		/* Key-off one second in: release the sustain/envelope. */
		if (schedule_horizon > (unsigned long long)RATE &&
		    xmp_schedule_event(ctx, (unsigned long long)RATE, 0, &off) != 0)
			fprintf(stderr, "schedule keyoff@%d failed\n", RATE);

		/* A cut two seconds in with the original anti-click decay. */
		if (schedule_horizon > 2ULL * RATE &&
		    xmp_schedule_event(ctx, 2ULL * RATE, 0, &cut) != 0)
			fprintf(stderr, "schedule cut@2s failed\n");
	}

	/*
	 * Host render loop: pull fixed-size chunks.  xmp_play_timed_buffer()
	 * returns the number of frames actually generated (normally the
	 * requested count); at song end it may return a short count and later
	 * calls return 0.  Position counts delivered frames, never channels.
	 */
	while (rendered < total_frames) {
		int want = CHUNK_FRAMES;
		int got;
		unsigned long long pos = 0;

		if ((unsigned long long)want > total_frames - rendered)
			want = (int)(total_frames - rendered);

		got = xmp_play_timed_buffer(ctx, chunk, want);
		if (got < 0) {
			fprintf(stderr, "xmp_play_timed_buffer error: %d\n", got);
			break;
		}
		if (got == 0) {
			/* Song finished before the requested duration. */
			break;
		}

		if (write_all(out, chunk, (size_t)got * out_chn * sizeof(short)) != 0) {
			perror("write output");
			break;
		}
		rendered += (unsigned long long)got;

		if (xmp_get_timed_position(ctx, &pos) == 0 &&
		    (rendered % (unsigned long long)(CHUNK_FRAMES * 8) < CHUNK_FRAMES)) {
			fprintf(stderr,
				"rendered %llu frames (position %llu)\n",
				rendered, pos);
		}

		/*
		 * Typical host pattern: input handling between reads can add
		 * an event at the current position.  It is accepted as long
		 * as at >= position; at == position takes effect before the
		 * next sample.  Example (uncomment to try):
		 *
		 *   struct xmp_event e = make_note(72, 1, 60);
		 *   xmp_schedule_event(ctx, pos, 1, &e);
		 */
		(void)pos;
	}

	fprintf(stderr, "wrote %llu frames (%s, %d Hz)\n",
		rendered, mono ? "mono" : "stereo", RATE);

	xmp_end_player(ctx);
	xmp_release_module(ctx);
	xmp_free_context(ctx);
	if (out != stdout)
		fclose(out);

	return 0;
}
