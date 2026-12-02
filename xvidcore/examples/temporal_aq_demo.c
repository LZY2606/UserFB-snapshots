/*****************************************************************************
 *
 *  XVID MPEG-4 VIDEO CODEC
 *  - Global temporal AQ demonstration -
 *
 *  Generates a synthetic YUV420 sequence containing moving, static and
 *  occluded texture, encodes it through the bounded three-input window
 *  of XVID_GLOBAL_TEMPORAL_AQ and writes the raw MPEG-4 (m4v) stream to
 *  the path given on the command line.
 *
 *  Usage: temporal_aq_demo <output.m4v>
 *
 *  Plain C99; only libxvidcore, libm and libpthread are required.
 *
 *  This program is free software ; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation ; either version 2 of the License, or
 *  (at your option) any later version.
 *
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xvid.h"
#include "motion/temporal_aq.h"

#define W 64
#define H 48
#define MB_COUNT (W * H / 256)
#define IMG_SIZE (W * H * 3 / 2)
#define FRAMES 14

static void
fill_frame(unsigned char *buf, int n)
{
	int x, y;
	unsigned char *yplane = buf;
	unsigned char *uplane = buf + W * H;
	unsigned char *vplane = buf + W * H + W * H / 4;

	/* textured background with a static band and a moving block that is
	 * occluded halfway through the sequence. */
	int block_x = (n * 7) % (W - 16);
	int block_y = 8 + ((n * 5) % (H - 32));
	int occluded = (n >= 7);

	for (y = 0; y < H; y++) {
		for (x = 0; x < W; x++) {
			int v = (x * 13 + y * 7 + ((x / 8 + y / 8) & 1) * 73) & 255;
			if (y >= 4 && y < 12)
				v = (v + 64) & 255;				/* static band */
			if (!occluded &&
				x >= block_x && x < block_x + 16 &&
				y >= block_y && y < block_y + 16)
				v = (200 + n * 3) & 255;			/* moving block */
			yplane[y * W + x] = (unsigned char) v;
		}
	}

	for (y = 0; y < H / 2; y++)
		for (x = 0; x < W / 2; x++) {
			uplane[y * (W / 2) + x] =
				(unsigned char) (128 + 40 * ((n + x) & 1));
			vplane[y * (W / 2) + x] =
				(unsigned char) (128 - 40 * ((n + y) & 1));
		}
}

static void
set_image(xvid_image_t *im, unsigned char *buf)
{
	im->csp = XVID_CSP_PLANAR;
	im->plane[0] = buf;
	im->plane[1] = buf + W * H;
	im->plane[2] = buf + W * H + W * H / 4;
	im->stride[0] = W;
	im->stride[1] = im->stride[2] = W / 2;
}

static void
print_diag(void *handle, unsigned accepted, unsigned encoded)
{
	xvid_temporal_aq_stats_t s;
	double importance[MB_COUNT];
	unsigned char qp[MB_COUNT];

	if (xvid_temporal_aq_get(handle, &s, importance, qp, MB_COUNT) != 1) {
		fprintf(stderr, "diagnostics query failed\n");
		exit(4);
	}
	printf("  accepted=%llu encoded=%llu pending=%d frame_index=%lld\n",
		   (unsigned long long) s.accepted,
		   (unsigned long long) s.encoded,
		   s.pending, (long long) s.frame_index);
	printf("  feedback_mass=%.6f propagated_mass=%.6f "
		   "projection_cost=%.6f\n",
		   s.feedback_mass, s.propagated_mass, s.projection_cost);
	if (encoded) {
		int i;
		printf("  planned qp:");
		for (i = 0; i < MB_COUNT; i++)
			printf(" %u", (unsigned) qp[i]);
		printf("\n");
	}
	if (s.accepted != accepted || s.encoded != encoded) {
		fprintf(stderr, "counter mismatch\n");
		exit(5);
	}
}

int
main(int argc, char **argv)
{
	xvid_gbl_init_t gbl;
	xvid_enc_create_t create;
	xvid_dec_create_t dcreate;
	void *encoder = NULL;
	void *decoder = NULL;
	FILE *out;
	unsigned char *input;
	unsigned char *stream;
	unsigned n;
	uint64_t accepted = 0, encoded = 0;
	long bytes = 0;
	int rc = 0;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <output.m4v>\n", argv[0]);
		return 2;
	}

	out = fopen(argv[1], "wb");
	if (out == NULL) {
		fprintf(stderr, "cannot open %s\n", argv[1]);
		return 2;
	}

	input = (unsigned char *) malloc(IMG_SIZE);
	stream = (unsigned char *) malloc(262144);
	if (input == NULL || stream == NULL)
		return 3;

	memset(&gbl, 0, sizeof(gbl));
	gbl.version = XVID_VERSION;
	gbl.cpu_flags = XVID_CPU_FORCE;
	if (xvid_global(NULL, XVID_GBL_INIT, &gbl, NULL) != 0)
		return 3;

	memset(&create, 0, sizeof(create));
	create.version = XVID_VERSION;
	create.width = W;
	create.height = H;
	create.fincr = 1;
	create.fbase = 25;
	create.max_key_interval = 1000;
	create.num_threads = 1;
	create.num_slices = 1;
	create.max_bframes = 0;
	create.profile = 0xf5;
	create.global = XVID_GLOBAL_TEMPORAL_AQ;

	if (xvid_encore(NULL, XVID_ENC_CREATE, &create, NULL) != 0) {
		fprintf(stderr, "encoder creation failed\n");
		return 3;
	}
	encoder = create.handle;

	memset(&dcreate, 0, sizeof(dcreate));
	dcreate.version = XVID_VERSION;
	dcreate.width = W;
	dcreate.height = H;
	if (xvid_decore(NULL, XVID_DEC_CREATE, &dcreate, NULL) != 0)
		return 3;
	decoder = dcreate.handle;

	printf("temporal_aq_demo: %d frames, window waits two inputs before "
		   "the first output\n", FRAMES);

	for (n = 0; n < FRAMES; n++) {
		xvid_enc_frame_t frame;
		xvid_enc_stats_t estats;
		int len;

		/* the input buffer is reused immediately after every call */
		fill_frame(input, n);

		memset(&frame, 0, sizeof(frame));
		memset(&estats, 0, sizeof(estats));
		frame.version = estats.version = XVID_VERSION;
		frame.bitstream = stream;
		frame.length = 262144;
		frame.type = (n == 0 || n == 9) ? XVID_TYPE_IVOP
									   : XVID_TYPE_PVOP;
		frame.quant = 12;
		frame.vop_flags = XVID_VOP_HALFPEL | XVID_VOP_MODEDECISION_RD |
						  XVID_VOP_TRELLISQUANT;
		frame.motion = XVID_ME_ADVANCEDDIAMOND16 |
					   XVID_ME_HALFPELREFINE16;
		set_image(&frame.input, input);

		len = xvid_encore(encoder, XVID_ENC_ENCODE, &frame, &estats);
		if (len < 0) {
			fprintf(stderr, "encode failed at frame %u: %d\n", n, len);
			rc = 6;
			goto done;
		}
		accepted++;
		if (len == 0) {
			printf("frame %2u: queued (no output yet)\n", n);
		} else {
			unsigned char decoded[IMG_SIZE];
			xvid_dec_frame_t dframe;
			xvid_dec_stats_t dstats;
			int off = 0, found = 0;

			fwrite(stream, 1, (size_t) len, out);
			bytes += len;
			encoded++;

			memset(&dframe, 0, sizeof(dframe));
			memset(&dstats, 0, sizeof(dstats));
			dframe.version = dstats.version = XVID_VERSION;
			dframe.bitstream = stream;
			dframe.length = len;
			dframe.general = XVID_LOWDELAY;
			set_image(&dframe.output, decoded);
			while (off < len) {
				int used = xvid_decore(decoder, XVID_DEC_DECODE,
									   &dframe, &dstats);
				if (used <= 0)
					break;
				off += used;
				dframe.bitstream = stream + off;
				dframe.length = len - off;
				if (dstats.type > 0)
					found = 1;
			}
			if (!found) {
				fprintf(stderr, "decoder produced no frame\n");
				rc = 7;
				goto done;
			}
			printf("frame %2u: emitted %d bytes (output #%llu)\n",
				   n, len, (unsigned long long) encoded);
		}
		print_diag(encoder, accepted, encoded);
	}

	/* drain the short tail; no further pictures are accepted */
	for (;;) {
		xvid_enc_frame_t frame;
		int len;

		memset(&frame, 0, sizeof(frame));
		frame.version = XVID_VERSION;
		frame.input.csp = XVID_CSP_NULL;
		frame.bitstream = stream;
		frame.length = 262144;

		len = xvid_encore(encoder, XVID_ENC_ENCODE, &frame, NULL);
		if (len == XVID_ERR_END)
			break;
		if (len <= 0) {
			fprintf(stderr, "flush failed: %d\n", len);
			rc = 8;
			goto done;
		}
		fwrite(stream, 1, (size_t) len, out);
		bytes += len;
		encoded++;
		printf("flush: emitted %d bytes (output #%llu)\n",
			   len, (unsigned long long) encoded);
		print_diag(encoder, accepted, encoded);
	}

	printf("temporal_aq_demo: inputs=%llu outputs=%llu bytes=%ld -> %s\n",
		   (unsigned long long) accepted,
		   (unsigned long long) encoded, bytes, argv[1]);

done:
	if (encoder)
		xvid_encore(encoder, XVID_ENC_DESTROY, NULL, NULL);
	if (decoder)
		xvid_decore(decoder, XVID_DEC_DESTROY, NULL, NULL);
	free(input);
	free(stream);
	fclose(out);
	return rc;
}
