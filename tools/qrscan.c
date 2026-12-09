/* qrscan: decode every QR code in one or more binary PGM (P5) images.
 *
 * usage: qrscan [-r REPEAT] image.pgm...
 * stdout: one block per image (deterministic); stderr: timing summary.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
#include "quirc.h"

static int read_token(FILE *f, char *buf, int n)
{
	int c, i = 0;
	for (;;) {
		c = fgetc(f);
		if (c == '#') { while (c != '\n' && c != EOF) c = fgetc(f); continue; }
		if (c == EOF) return -1;
		if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
	}
	while (c != EOF && c != ' ' && c != '\t' && c != '\n' && c != '\r' && i < n - 1) {
		buf[i++] = (char)c;
		c = fgetc(f);
	}
	buf[i] = 0;
	return 0;
}

static uint8_t *load_pgm(const char *path, int *w, int *h)
{
	FILE *f = fopen(path, "rb");
	char tok[32];
	uint8_t *img;
	int maxv;

	if (!f) { perror(path); return NULL; }
	if (read_token(f, tok, sizeof(tok)) || strcmp(tok, "P5")) goto bad;
	if (read_token(f, tok, sizeof(tok))) goto bad;
	*w = atoi(tok);
	if (read_token(f, tok, sizeof(tok))) goto bad;
	*h = atoi(tok);
	if (read_token(f, tok, sizeof(tok))) goto bad;
	maxv = atoi(tok);
	if (*w <= 0 || *h <= 0 || maxv != 255) goto bad;
	img = malloc((size_t)*w * *h);
	if (!img || fread(img, 1, (size_t)*w * *h, f) != (size_t)*w * *h) { free(img); goto bad; }
	fclose(f);
	return img;
bad:
	fprintf(stderr, "%s: not a binary 8-bit PGM\n", path);
	fclose(f);
	return NULL;
}

static double cpu_seconds(void)
{
	struct rusage ru;
	getrusage(RUSAGE_SELF, &ru);
	return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 +
	       ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

static void report(struct quirc *q, const char *name)
{
	int n = quirc_count(q);
	int i;

	printf("image %s grids %d\n", name, n);
	for (i = 0; i < n; i++) {
		static struct quirc_code code;
		static struct quirc_data data;
		quirc_decode_error_t err;
		int k;

		quirc_extract(q, i, &code);
		err = quirc_decode(&code, &data);
		if (err == QUIRC_ERROR_DATA_ECC) {
			quirc_flip(&code);
			err = quirc_decode(&code, &data);
		}
		printf("  grid %d size %d corners", i, code.size);
		for (k = 0; k < 4; k++)
			printf(" %d,%d", code.corners[k].x, code.corners[k].y);
		if (err) {
			printf(" error %s\n", quirc_strerror(err));
			continue;
		}
		printf(" v%d ecc%d mask%d type%d eci%u len %d data ",
		       data.version, data.ecc_level, data.mask, data.data_type,
		       (unsigned)data.eci, data.payload_len);
		for (k = 0; k < data.payload_len; k++)
			printf("%02x", data.payload[k]);
		printf("\n");
	}
}

int main(int argc, char **argv)
{
	int repeat = 1;
	int argi = 1;
	double total = 0;
	struct quirc *q;

	if (argc > 2 && !strcmp(argv[1], "-r")) {
		repeat = atoi(argv[2]);
		argi = 3;
	}
	if (argi >= argc || repeat < 1) {
		fprintf(stderr, "usage: qrscan [-r REPEAT] image.pgm...\n");
		return 2;
	}

	q = quirc_new();
	if (!q) return 1;

	for (; argi < argc; argi++) {
		int w, h, r;
		uint8_t *img = load_pgm(argv[argi], &w, &h);
		double t0, dt;

		if (!img) return 1;
		if (quirc_resize(q, w, h) < 0) { fprintf(stderr, "resize failed\n"); return 1; }
		t0 = cpu_seconds();
		for (r = 0; r < repeat; r++) {
			uint8_t *buf = quirc_begin(q, NULL, NULL);
			memcpy(buf, img, (size_t)w * h);
			quirc_end(q);
		}
		dt = (cpu_seconds() - t0) / repeat;
		total += dt;
		report(q, argv[argi]);
		fprintf(stderr, "%-40s %5dx%-5d %8.2f ms/frame\n", argv[argi], w, h, dt * 1e3);
		free(img);
	}
	fprintf(stderr, "total %.2f ms/frame-set\n", total * 1e3);
	quirc_destroy(q);
	return 0;
}
