/*
 * gen_bridge_fixtures.c
 *
 * Build gap-bridging test material from a real 48 kHz 3F2R AC-3 stream.
 * The program cannot (and must not) re-encode AC-3; instead it walks the
 * frame boundaries with liba52's own a52_syncinfo() and emits, for each
 * requested gap length, a stream in which the middle frame(s) have been
 * removed together with a text manifest describing where the gap is.  The
 * decoder test harness replays the original contiguous stream up to the
 * gap, hands the first frame after the removed region to a52_bridge_frame()
 * and checks the reconstructed dropout against the untouched material.
 *
 * Usage: gen_bridge_fixtures <input.ac3> <out-dir>
 * No network access is performed; only local files are read and written.
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "a52.h"

#define MAX_FRAMES 64
#define PREFIX 4		/* good frames kept before each gap */

struct frame_info {
    long offset;
    int size;
    int flags;
    int sample_rate;
    int bit_rate;
};

static int load_frames (const char * path, uint8_t ** buf, long * total,
			struct frame_info * fi, int * count)
{
    FILE * f = fopen (path, "rb");
    long pos = 0;
    int n = 0;
    if (!f)
	return 0;
    if (fseek (f, 0, SEEK_END)) { fclose (f); return 0; }
    *total = ftell (f);
    rewind (f);
    *buf = malloc ((size_t) *total + 16);
    if (!*buf || fread (*buf, 1, (size_t) *total, f) != (size_t) *total) {
	free (*buf); fclose (f); return 0;
    }
    fclose (f);

    while (pos < *total && n < MAX_FRAMES) {
	int size = a52_syncinfo (*buf + pos, &fi[n].flags,
				 &fi[n].sample_rate, &fi[n].bit_rate);
	if (size <= 0)
	    return 0;
	fi[n].offset = pos;
	fi[n].size = size;
	pos += size;
	n++;
    }
    *count = n;
    return n >= PREFIX + 3;
}

static int write_all (const char * path, const uint8_t * data, long len)
{
    FILE * f = fopen (path, "wb");
    if (!f)
	return 0;
    if (fwrite (data, 1, (size_t) len, f) != (size_t) len) {
	fclose (f); return 0;
    }
    fclose (f);
    return 1;
}

static int emit_gap (const char * out_dir, const char * tag,
		     const uint8_t * buf, const struct frame_info * fi,
		     int count, unsigned missing)
{
    char path[512], manifest[512];
    FILE * mf;
    long len = 0;
    int gap_start = PREFIX;
    int future = gap_start + (int) missing;
    int i;
    uint8_t * out;

    if (future >= count)
	return 0;
    for (i = 0; i < count; i++)
	if (i < gap_start || i >= future)
	    len += fi[i].size;
    out = malloc ((size_t) len);
    if (!out)
	return 0;
    len = 0;
    for (i = 0; i < count; i++)
	if (i < gap_start || i >= future) {
	    memcpy (out + len, buf + fi[i].offset, (size_t) fi[i].size);
	    len += fi[i].size;
	}

    snprintf (path, sizeof (path), "%s/%s-gap%u.ac3", out_dir, tag, missing);
    if (!write_all (path, out, len)) { free (out); return 0; }
    free (out);

    snprintf (manifest, sizeof (manifest), "%s/%s-gap%u.txt",
	      out_dir, tag, missing);
    mf = fopen (manifest, "wb");
    if (!mf)
	return 0;
    fprintf (mf, "source_frames=%d\n", count);
    fprintf (mf, "prefix_frames=%d\n", PREFIX);
    fprintf (mf, "missing_frames=%u\n", missing);
    fprintf (mf, "future_frame_index=%d\n", future);
    fprintf (mf, "future_frame_offset=%ld\n", fi[future].offset);
    fprintf (mf, "future_frame_size=%d\n", fi[future].size);
    fprintf (mf, "frame_size=%d\n", fi[0].size);
    fprintf (mf, "sample_rate=%d\n", fi[0].sample_rate);
    fprintf (mf, "flags=%d\n", fi[0].flags);
    fclose (mf);
    return 1;
}

int main (int argc, char ** argv)
{
    uint8_t * buf = NULL;
    long total;
    struct frame_info fi[MAX_FRAMES];
    int count = 0, i;
    const char * tag;
    static const unsigned gaps[] = {1, 2};

    if (argc != 3) {
	fprintf (stderr, "usage: %s <input.ac3> <out-dir>\n", argv[0]);
	return 2;
    }
    if (!load_frames (argv[1], &buf, &total, fi, &count)) {
	fprintf (stderr, "failed to parse frames from %s\n", argv[1]);
	return 2;
    }
    if (fi[0].sample_rate != 48000 ||
	(fi[0].flags & A52_CHANNEL_MASK) != A52_3F2R) {
	fprintf (stderr, "source must be 48 kHz 3F2R AC-3\n");
	free (buf);
	return 2;
    }

    tag = strrchr (argv[1], '/');
    tag = tag ? tag + 1 : argv[1];
    /* strip a trailing .ac3 for a stable tag */
    {
	char base[256];
	size_t l = strlen (tag);
	snprintf (base, sizeof (base), "%s", tag);
	if (l > 4 && strcmp (base + l - 4, ".ac3") == 0)
	    base[l - 4] = '\0';
	tag = strdup (base);
    }

    for (i = 0; i < (int) (sizeof (gaps) / sizeof (gaps[0])); i++)
	if (!emit_gap (argv[2], tag, buf, fi, count, gaps[i])) {
	    fprintf (stderr, "failed to emit gap %u\n", gaps[i]);
	    free (buf);
	    return 2;
	}

    printf ("GENERATED %s: %d frames, gaps 1 and 2 written to %s\n",
	    argv[1], count, argv[2]);
    free (buf);
    return 0;
}
