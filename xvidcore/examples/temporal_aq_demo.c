/*****************************************************************************
 *
 *  temporal_aq_demo.c - XVID_GLOBAL_TEMPORAL_AQ usage example
 *
 *  Generates a small deterministic YUV420 sequence containing moving
 *  textured blocks, a slowly scrolling gradient and a static high-frequency
 *  region (motion / static / occlusion-like content), encodes it through the
 *  global temporal AQ pipeline and writes the elementary MPEG-4 stream to
 *  the path given as argv[1].
 *
 *  The temporal AQ encoder keeps a bounded window of three copied inputs:
 *  the first two xvid_encore() calls return 0 (no output); the third call
 *  emits the OLDEST frame.  Remaining frames are drained with XVID_CSP_NULL
 *  flush calls; one further flush call returns XVID_ERR_END.  Diagnostics
 *  (counters, feedback / propagation masses, projection cost and the planned
 *  QP chain) are printed after every emitted root.
 *
 *  Build (as the task harness does):
 *    cc -std=c99 -O2 -Ixvidcore/src temporal_aq_demo.c \
 *       ../.task-build/codec/libxvidcore.a -lm -lpthread -o temporal_aq_demo
 *
 ****************************************************************************/

#include "xvid.h"
#include "motion/temporal_aq.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

enum {
	W = 96, H = 96,
	MB_COUNT = (W / 16) * (H / 16),
	N_FRAMES = 16,
	PLANE_Y = W * H,
	PLANE_UV = (W / 2) * (H / 2),
	FRAME_SIZE = PLANE_Y + 2 * PLANE_UV,
	STREAM_CAP = 1 << 20
};

/* deterministic xorshift PRNG for the static texture / noise */
static uint32_t rng_state = 0x12345678u;
static uint32_t rng_next(void)
{
	uint32_t x = rng_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	rng_state = x;
	return x;
}

static void fill_frame(unsigned char *img, int n)
{
	unsigned char *y = img;
	unsigned char *u = img + PLANE_Y;
	unsigned char *v = img + PLANE_Y + PLANE_UV;
	int x, yy;
	int block_x = (n * 7) % (W - 24);
	int block_y = (n * 5) % (H - 24);

	for (yy = 0; yy < H; ++yy) {
		for (x = 0; x < W; ++x) {
			int val = (x * 3 + yy * 5 + n * 11) & 255;
			/* scrolling soft gradient */
			val = (val * 3 + 128) >> 2;
			/* moving 24x24 high-frequency textured block */
			if (x >= block_x && x < block_x + 24 &&
			    yy >= block_y && yy < block_y + 24) {
				int cx = x - block_x, cy = yy - block_y;
				val = ((cx ^ cy ^ (n & 7)) & 1) ? 220 : 40;
			}
			/* static checker texture in the corner */
			if (x >= W - 24 && yy >= H - 24) {
				int cx = x - (W - 24), cy = yy - (H - 24);
				if (((cx >> 1) + (cy >> 1)) & 1)
					val = (val + 96) & 255;
			}
			/* sparse deterministic grain */
			if (((x * 31 + yy * 17 + n * 13) & 31) == 0)
				val = (int)(val + (rng_next() & 31) - 16) & 255;
			y[yy * W + x] = (unsigned char)val;
		}
	}
	for (yy = 0; yy < H / 2; ++yy) {
		for (x = 0; x < W / 2; ++x) {
			u[yy * (W / 2) + x] = (unsigned char)(128 + ((x + n) & 15) - 8);
			v[yy * (W / 2) + x] = (unsigned char)(128 + ((yy + n) & 15) - 8);
		}
	}
}

static void print_diag(void *handle, uint64_t expect_accepted,
                       uint64_t expect_encoded)
{
	xvid_temporal_aq_stats_t st;
	double u[MB_COUNT];
	unsigned char q[MB_COUNT];
	int i;
	int qmin = 99, qmax = 0;

	memset(&st, 0, sizeof(st));
	if (xvid_temporal_aq_get(handle, &st, u, q, MB_COUNT) != 1) {
		printf("DIAG query failed\n");
		return;
	}
	for (i = 0; i < st.mb_count; ++i) {
		if (q[i] < qmin) qmin = q[i];
		if (q[i] > qmax) qmax = q[i];
	}
	printf("DIAG accepted=%llu encoded=%llu analyses=%llu pending=%d "
	       "frame_index=%lld mb_count=%d fb_mass=%.6f prop_mass=%.6f "
	       "cost=%.6f q[%d..%d]\n",
	       (unsigned long long)st.accepted,
	       (unsigned long long)st.encoded,
	       (unsigned long long)st.analyses,
	       st.pending,
	       (long long)st.frame_index,
	       st.mb_count,
	       st.feedback_mass, st.propagated_mass,
	       st.projection_cost, qmin, qmax);
	(void)expect_accepted;
	(void)expect_encoded;
}

static void set_image(xvid_image_t *im, unsigned char *buf)
{
	im->csp = XVID_CSP_PLANAR;
	im->plane[0] = buf;
	im->plane[1] = buf + PLANE_Y;
	im->plane[2] = buf + PLANE_Y + PLANE_UV;
	im->plane[3] = NULL;
	im->stride[0] = W;
	im->stride[1] = W / 2;
	im->stride[2] = W / 2;
	im->stride[3] = 0;
}

int main(int argc, char **argv)
{
	const char *path = (argc > 1) ? argv[1] : "temporal-aq-demo.m4v";
	xvid_gbl_init_t ginit;
	xvid_enc_create_t create;
	xvid_enc_frame_t frame;
	xvid_enc_stats_t stats;
	unsigned char *input;
	unsigned char *stream;
	FILE *fp;
	int n;
	uint64_t inputs = 0, outputs = 0, bytes = 0;
	int flush_calls = 0, ended = 0;

	memset(&ginit, 0, sizeof(ginit));
	ginit.version = XVID_VERSION;
	ginit.cpu_flags = XVID_CPU_FORCE;
	if (xvid_global(NULL, XVID_GBL_INIT, &ginit, NULL) != 0) {
		fprintf(stderr, "xvid_global init failed\n");
		return 1;
	}

	memset(&create, 0, sizeof(create));
	create.version = XVID_VERSION;
	create.profile = 0xf5; /* XVID_PROFILE_AS_L3 */
	create.width = W;
	create.height = H;
	create.fincr = 1;
	create.fbase = 25;
	create.max_key_interval = 1000;
	create.num_threads = 1;
	create.num_slices = 1;
	create.max_bframes = 0;
	create.num_plugins = 0;
	create.num_zones = 0;
	create.global = XVID_GLOBAL_TEMPORAL_AQ;

	if (xvid_encore(NULL, XVID_ENC_CREATE, &create, NULL) != 0) {
		fprintf(stderr, "TAQ encoder create failed\n");
		return 2;
	}
	printf("TEMPORAL_AQ_DEMO create ok W=%d H=%d mb=%d flag=0x%x\n",
	       W, H, MB_COUNT, XVID_GLOBAL_TEMPORAL_AQ);
	print_diag(create.handle, 0, 0);

	fp = fopen(path, "wb");
	if (!fp) {
		fprintf(stderr, "cannot open output %s\n", path);
		return 3;
	}
	input = (unsigned char *)malloc(FRAME_SIZE);
	stream = (unsigned char *)malloc(STREAM_CAP);
	if (!input || !stream) {
		fprintf(stderr, "out of memory\n");
		return 4;
	}

	for (n = 0; n < N_FRAMES; ++n) {
		int len;
		fill_frame(input, n);

		memset(&frame, 0, sizeof(frame));
		memset(&stats, 0, sizeof(stats));
		frame.version = XVID_VERSION;
		stats.version = XVID_VERSION;
		frame.bitstream = stream;
		frame.length = STREAM_CAP;
		frame.type = (n == 0) ? XVID_TYPE_IVOP : XVID_TYPE_PVOP;
		frame.quant = 12;                 /* base q in the allowed 3..29 */
		frame.vop_flags = XVID_VOP_HALFPEL | XVID_VOP_MODEDECISION_RD |
		                  XVID_VOP_TRELLISQUANT;
		frame.motion = XVID_ME_ADVANCEDDIAMOND16 |
		               XVID_ME_HALFPELREFINE16;
		set_image(&frame.input, input);

		len = xvid_encore(create.handle, XVID_ENC_ENCODE, &frame, &stats);
		if (len < 0) {
			fprintf(stderr, "encode input %d failed: %d\n", n, len);
			return 5;
		}
		++inputs;
		if (len > 0) {
			fwrite(stream, 1, (size_t)len, fp);
			bytes += (uint64_t)len;
			++outputs;
			printf("INPUT n=%d -> root output #%llu bytes=%d stats.quant=%d\n",
			       n, (unsigned long long)outputs - 1, len, stats.quant);
			print_diag(create.handle, inputs, outputs);
		} else {
			printf("INPUT n=%d queued (window fill, no output)\n", n);
		}
		/* The TAQ module copied the pixels; reuse the caller buffer at once. */
		memset(input, 0, FRAME_SIZE);
	}

	/* drain the residual two-frame tail, then expect XVID_ERR_END */
	while (flush_calls < N_FRAMES + 4) {
		int len;
		memset(&frame, 0, sizeof(frame));
		memset(&stats, 0, sizeof(stats));
		frame.version = XVID_VERSION;
		stats.version = XVID_VERSION;
		frame.input.csp = XVID_CSP_NULL;
		frame.bitstream = stream;
		frame.length = STREAM_CAP;
		len = xvid_encore(create.handle, XVID_ENC_ENCODE, &frame, &stats);
		++flush_calls;
		if (len == XVID_ERR_END) {
			ended = 1;
			printf("FLUSH call %d -> XVID_ERR_END\n", flush_calls);
			break;
		}
		if (len < 0) {
			fprintf(stderr, "flush failed: %d\n", len);
			return 6;
		}
		fwrite(stream, 1, (size_t)len, fp);
		bytes += (uint64_t)len;
		++outputs;
		printf("FLUSH call %d -> tail output #%llu bytes=%d\n",
		       flush_calls, (unsigned long long)outputs - 1, len);
		print_diag(create.handle, inputs, outputs);
	}

	fclose(fp);
	free(input);
	free(stream);

	if (xvid_encore(create.handle, XVID_ENC_DESTROY, NULL, NULL) != 0)
		fprintf(stderr, "destroy failed\n");

	printf("TEMPORAL_AQ_DEMO path=%s inputs=%llu outputs=%llu bytes=%llu "
	       "flush_calls=%d end=%d\n",
	       path, (unsigned long long)inputs, (unsigned long long)outputs,
	       (unsigned long long)bytes, flush_calls, ended);
	if (!ended || outputs != (uint64_t)N_FRAMES || bytes == 0) {
		fprintf(stderr, "TEMPORAL_AQ_DEMO incomplete\n");
		return 7;
	}
	puts("TEMPORAL_AQ_DEMO_COMPLETE");
	return 0;
}
