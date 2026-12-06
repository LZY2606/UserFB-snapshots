/*
 * gen_bridge_material.c
 *
 * C material generator for the a52 gap-bridging contract tests.
 *
 * The shipped fixtures/fixtures/surround{,-mixed}.ac3 are small 48 kHz
 * 3F2R+LFE streams of generated sine material (13 frames of 1536 bytes
 * each, every frame carrying a valid AC-3 CRC).  The bridge contract needs
 * a handful of deterministic scenario materials that are awkward to keep
 * as checked-in binaries, so this tool derives them from the shipped
 * streams with plain C file/byte operations (no external decoder, no
 * network):
 *
 *   bridge-window-sur.ac3    frames 0..9 of surround.ac3
 *                            (every block switch is long; all-long endpoints)
 *   bridge-window-mixed.ac3  frames 0..9 of surround-mixed.ac3
 *                            (deterministic per-block switch pattern:
 *                             B0 short on L/SL, B1 short on R,
 *                             B2/B5 short on C/SR; the block-5 left
 *                             endpoint and block-0 right endpoint both
 *                             contain short channels)
 *   bridge-crc-bad.ac3       one mixed frame with a payload byte flipped
 *                            and the CRC left stale (CRC rejection case)
 *   bridge-syntax-bad.ac3    one mixed frame with a block-syntax byte
 *                            mutated and its CRC recomputed (CRC valid,
 *                            but the block parser rejects the frame)
 *   manifest.txt             description of the generated material and
 *                            the exact mutation offsets
 *
 * Usage:
 *   cc -std=gnu11 -O2 -Iinclude tools/gen_bridge_material.c \
 *      -o .task-build/gen_bridge_material
 *   .task-build/gen_bridge_material [fixtures-dir] [output-dir]
 *
 * Defaults: fixtures/ and .task-build/material (paths are relative to the
 * repository root, as when task_support/run.sh invokes the tool).
 *
 * This program is part of the liba52 bridge task material; see COPYING.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>

#define FRAME_SIZE	1536
#define SOURCE_FRAMES	13
#define WINDOW_FRAMES	10
#define MUTATE_FRAME	4	/* mixed F4: same frame the contract uses */
#define CRC_BAD_OFFSET	100	/* payload byte; flip without CRC repair */
#define SYNTAX_OFFSET	10	/* block-syntax byte; flip then repair CRC */

static uint16_t crc_table[256];

static void crc_init (void)
{
    int i, j;

    for (i = 0; i < 256; i++) {
	uint16_t c = (uint16_t) i << 8;

	for (j = 0; j < 8; j++)
	    c = (c & 0x8000) ? (uint16_t) ((c << 1) ^ 0x8005)
			      : (uint16_t) (c << 1);
	crc_table[i] = c;
    }
}

/* AC-3 residual CRC: correct frames return 0 over bytes [2, length). */
static uint16_t crc_residual (const uint8_t * p, size_t n)
{
    uint16_t crc = 0;

    while (n--)
	crc = (uint16_t) ((crc << 8) ^
			  crc_table[((crc >> 8) ^ *p++) & 0xff]);
    return crc;
}

/* Set crc1 (bytes 2..3) so the frame's residual CRC is zero. */
static void crc_repair (uint8_t * frame)
{
    unsigned candidate;

    for (candidate = 0; candidate < 65536; candidate++) {
	frame[2] = (uint8_t) (candidate >> 8);
	frame[3] = (uint8_t) candidate;
	if (crc_residual (frame + 2, FRAME_SIZE - 2) == 0)
	    return;
    }
    fprintf (stderr, "warning: could not repair CRC\n");
}

static uint8_t * read_file (const char * path, size_t * length)
{
    FILE * f = fopen (path, "rb");
    long n;
    uint8_t * buf;

    if (f == NULL) {
	perror (path);
	return NULL;
    }
    if (fseek (f, 0, SEEK_END) != 0) {
	fclose (f);
	return NULL;
    }
    n = ftell (f);
    rewind (f);
    buf = malloc ((size_t) n + 16);
    if (buf == NULL) {
	fclose (f);
	return NULL;
    }
    if (fread (buf, 1, (size_t) n, f) != (size_t) n) {
	fclose (f);
	free (buf);
	return NULL;
    }
    fclose (f);
    *length = (size_t) n;
    return buf;
}

static int write_file (const char * path, const uint8_t * data, size_t length)
{
    FILE * f = fopen (path, "wb");

    if (f == NULL) {
	perror (path);
	return -1;
    }
    if (fwrite (data, 1, length, f) != length) {
	fclose (f);
	return -1;
    }
    if (fclose (f) != 0)
	return -1;
    return 0;
}

/* Concatenate the first WINDOW_FRAMES frames of src into dst. */
static int make_window (const uint8_t * src, const char * out_path)
{
    return write_file (out_path, src, (size_t) WINDOW_FRAMES * FRAME_SIZE);
}

int main (int argc, char ** argv)
{
    const char * fixtures_dir = argc > 1 ? argv[1] : "fixtures";
    const char * out_dir = argc > 2 ? argv[2] : ".task-build/material";
    char path[1024];
    size_t sn_len = 0, sm_len = 0;
    uint8_t * sur, * mix;
    uint8_t * crc_bad, * syntax_bad;
    FILE * manifest;
    int f;

    crc_init ();

    snprintf (path, sizeof (path), "%s/surround.ac3", fixtures_dir);
    sur = read_file (path, &sn_len);
    snprintf (path, sizeof (path), "%s/surround-mixed.ac3", fixtures_dir);
    mix = read_file (path, &sm_len);
    if (sur == NULL || mix == NULL)
	return 1;
    if (sn_len != (size_t) SOURCE_FRAMES * FRAME_SIZE ||
	sm_len != (size_t) SOURCE_FRAMES * FRAME_SIZE) {
	fprintf (stderr, "unexpected fixture size sur=%zu mix=%zu\n",
		 sn_len, sm_len);
	return 1;
    }

    /* Every shipped frame must carry a valid residual CRC. */
    for (f = 0; f < SOURCE_FRAMES; f++) {
	if (crc_residual (sur + (size_t) f * FRAME_SIZE + 2,
			  FRAME_SIZE - 2) != 0) {
	    fprintf (stderr, "surround frame %d has bad CRC\n", f);
	    return 1;
	}
	if (crc_residual (mix + (size_t) f * FRAME_SIZE + 2,
			  FRAME_SIZE - 2) != 0) {
	    fprintf (stderr, "surround-mixed frame %d has bad CRC\n", f);
	    return 1;
	}
    }

    /* Create the output directory (EEXIST is fine; .task-build exists). */
    if (mkdir (out_dir, 0755) != 0 && errno != EEXIST) {
	/* A nested output directory may need its parent; the documented
	 * default lives under the existing .task-build directory. */
	perror (out_dir);
	return 1;
    }

    snprintf (path, sizeof (path), "%s/bridge-window-sur.ac3", out_dir);
    if (make_window (sur, path) != 0)
	return 1;
    snprintf (path, sizeof (path), "%s/bridge-window-mixed.ac3", out_dir);
    if (make_window (mix, path) != 0)
	return 1;

    crc_bad = malloc (FRAME_SIZE);
    syntax_bad = malloc (FRAME_SIZE);
    if (crc_bad == NULL || syntax_bad == NULL)
	return 1;

    /* CRC-failure material: flip a payload byte, keep the stale CRC. */
    memcpy (crc_bad, mix + (size_t) MUTATE_FRAME * FRAME_SIZE, FRAME_SIZE);
    crc_bad[CRC_BAD_OFFSET] ^= 0xFF;
    snprintf (path, sizeof (path), "%s/bridge-crc-bad.ac3", out_dir);
    if (write_file (path, crc_bad, FRAME_SIZE) != 0)
	return 1;
    if (crc_residual (crc_bad + 2, FRAME_SIZE - 2) == 0) {
	fprintf (stderr, "crc-bad material unexpectedly valid\n");
	return 1;
    }

    /* Syntax-failure material: mutate block syntax, repair the CRC so the
     * rejection happens at block parsing rather than CRC verification. */
    memcpy (syntax_bad, mix + (size_t) MUTATE_FRAME * FRAME_SIZE, FRAME_SIZE);
    syntax_bad[SYNTAX_OFFSET] ^= 0xFF;
    crc_repair (syntax_bad);
    snprintf (path, sizeof (path), "%s/bridge-syntax-bad.ac3", out_dir);
    if (write_file (path, syntax_bad, FRAME_SIZE) != 0)
	return 1;
    if (crc_residual (syntax_bad + 2, FRAME_SIZE - 2) != 0) {
	fprintf (stderr, "syntax-bad material CRC repair failed\n");
	return 1;
    }

    snprintf (path, sizeof (path), "%s/manifest.txt", out_dir);
    manifest = fopen (path, "wb");
    if (manifest == NULL) {
	perror (path);
	return 1;
    }
    fprintf (manifest,
	     "bridge material generated by tools/gen_bridge_material.c\n"
	     "source: %s/surround{,-mixed}.ac3 (48kHz 3F2R+LFE, 384k, "
	     "%d frames x %d bytes)\n\n"
	     "bridge-window-sur.ac3: first %d frames of surround.ac3;\n"
	     "  all blocks use long block switches (all-long endpoints).\n"
	     "bridge-window-mixed.ac3: first %d frames of "
	     "surround-mixed.ac3;\n"
	     "  deterministic per-block switch pattern per frame:\n"
	     "  B0 short ch0(L),ch3(SL); B1 short ch2(R);\n"
	     "  B2 and B5 short ch1(C),ch4(SR); B3=B0; B4=B1.\n"
	     "  Gap left endpoint is the pre-gap frame's B5 "
	     "(short C/SR);\n"
	     "  right endpoint is the future frame's B0 "
	     "(short L/SL).\n"
	     "bridge-crc-bad.ac3: mixed F%d with byte %d flipped and the\n"
	     "  AC-3 CRC left stale -> a52_bridge_frame must reject CRC.\n"
	     "bridge-syntax-bad.ac3: mixed F%d with syntax byte %d flipped\n"
	     "  and crc1 recomputed -> CRC passes but block parsing fails;\n"
	     "  the decoder instance must remain usable afterwards.\n",
	     fixtures_dir, SOURCE_FRAMES, FRAME_SIZE,
	     WINDOW_FRAMES, WINDOW_FRAMES,
	     MUTATE_FRAME, CRC_BAD_OFFSET, MUTATE_FRAME, SYNTAX_OFFSET);
    fclose (manifest);

    printf ("GEN_BRIDGE_MATERIAL ok dir=%s window_frames=%d "
	    "crc_bad_offset=%d syntax_bad_offset=%d\n",
	    out_dir, WINDOW_FRAMES, CRC_BAD_OFFSET, SYNTAX_OFFSET);

    free (syntax_bad);
    free (crc_bad);
    free (sur);
    free (mix);
    return 0;
}
