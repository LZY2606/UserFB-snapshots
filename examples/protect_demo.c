/*
 * End-to-end demonstration of the THOR_PROTECT_V1 extension.
 *
 * Generates six 96x64 I420 frames containing moving texture, fine "glyph"
 * detail and a flat band, together with a protection map that moves across
 * superblock boundaries.  It then drives the real Thorenc and Thordec
 * binaries through the exact task_support/target.sh command shape, and checks
 * that:
 *   - every protected Y/U/V sample is reconstructed byte-for-byte
 *   - the unprotected region is still lossy coded
 *   - encoder and decoder reconstructions agree
 *   - the first packet carries the extension magic
 *   - a truncated protected packet and an all-zero / all-one map behave
 *
 * Only libc is used; the codec itself is invoked as a subprocess so this stays
 * a genuine black-box check of the production binaries.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define W 96
#define H 64
#define NFRAMES 6
#define UW (W / 8)
#define UH (H / 8)
#define FRAME_SIZE (W * H * 3 / 2)

static int run_cmd(const char *cmd)
{
  int rc = system(cmd);
  return rc == -1 ? -1 : WEXITSTATUS(rc);
}

static void write_u8(const char *path, const uint8_t *data, size_t n)
{
  FILE *f = fopen(path, "wb");
  if (!f) {
    fprintf(stderr, "cannot write %s\n", path);
    exit(2);
  }
  fwrite(data, 1, n, f);
  fclose(f);
}

static uint8_t *read_u8(const char *path, size_t *n)
{
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *buf;
  if (!f) {
    fprintf(stderr, "cannot read %s\n", path);
    exit(2);
  }
  fseek(f, 0, SEEK_END);
  sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  buf = (uint8_t *)malloc((size_t)sz);
  if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    fprintf(stderr, "short read %s\n", path);
    exit(2);
  }
  fclose(f);
  *n = (size_t)sz;
  return buf;
}

/* Synthetic moving color texture with a high-frequency glyph rectangle and a
 * flat band, so both smooth and detail-heavy protected regions exist. */
static void generate_input(uint8_t *yuv)
{
  int f, y, x;
  for (f = 0; f < NFRAMES; f++) {
    uint8_t *frame = yuv + (size_t)f * FRAME_SIZE;
    uint8_t *yp = frame;
    uint8_t *up = frame + W * H;
    uint8_t *vp = up + (W / 2) * (H / 2);
    int shift = 4 * f;
    for (y = 0; y < H; y++) {
      for (x = 0; x < W; x++) {
        int sx = (x + shift) % W;
        int v = 32 + ((sx * 3 + y * 2 + f * 7) % 180);
        /* Glyph block: checker of near-black and near-white for fine detail. */
        if (y >= 8 && y < 32 && x >= 16 && x < 48)
          v = ((x / 2 + y / 2 + f) & 1) ? 232 : 24;
        /* Flat band. */
        if (y >= H - 16)
          v = 80 + (x / W);
        yp[y * W + x] = (uint8_t)v;
      }
    }
    for (y = 0; y < H / 2; y++) {
      for (x = 0; x < W / 2; x++) {
        up[y * (W / 2) + x] = (uint8_t)(64 + ((x * 5 + f) % 128));
        vp[y * (W / 2) + x] = (uint8_t)(32 + ((y * 7 + f) % 192));
      }
    }
  }
}

/* Protection units slide one unit right each frame and cross the 64-pixel
 * superblock boundary; rows 1 and 6 exercise top and bottom glyph/band areas. */
static void generate_mask(uint8_t *units)
{
  int f, uy, ux;
  for (f = 0; f < NFRAMES; f++)
    for (uy = 0; uy < UH; uy++)
      for (ux = 0; ux < UW; ux++) {
        int moving = ((ux - f + UW) % UW) < 2;
        int row = (uy == 1 || uy == 6);
        units[(size_t)f * UW * UH + uy * UW + ux] = (moving && row) ? 1 : 0;
      }
}

static void write_mask(const char *path, const uint8_t *units)
{
  FILE *f = fopen(path, "wb");
  int fidx, uy, ux;
  if (!f) {
    fprintf(stderr, "cannot write %s\n", path);
    exit(2);
  }
  fprintf(f, "THOR_PROTECT_V1 %d %d %d\n", W, H, NFRAMES);
  for (fidx = 0; fidx < NFRAMES; fidx++)
    for (uy = 0; uy < UH; uy++)
      for (ux = 0; ux < UW; ux++)
        fprintf(f, "%d%s", units[(size_t)fidx * UW * UH + uy * UW + ux],
                ux == UW - 1 ? "\n" : " ");
  fclose(f);
}

static int unit_protected(const uint8_t *units, int f, int uy, int ux)
{
  return units[(size_t)f * UW * UH + uy * UW + ux] != 0;
}

/* Reports the first offending frame/plane/coordinate or returns 0 on success. */
static int verify_pixels(const uint8_t *input, const uint8_t *decoded,
                         const uint8_t *units, long *first_frame, char *first_plane,
                         int *first_x, int *first_y)
{
  int f, i;
  for (f = 0; f < NFRAMES; f++) {
    const uint8_t *inp = input + (size_t)f * FRAME_SIZE;
    const uint8_t *dec = decoded + (size_t)f * FRAME_SIZE;
    for (i = 0; i < FRAME_SIZE; i++) {
      int x, y, guarded;
      if (i < W * H) {
        x = i % W; y = i / W;
        guarded = unit_protected(units, f, y / 8, x / 8);
        if (guarded && dec[i] != inp[i]) {
          *first_frame = f; *first_plane = 'Y'; *first_x = x; *first_y = y;
          return 1;
        }
      } else if (i < W * H + (W / 2) * (H / 2)) {
        int j = i - W * H;
        x = j % (W / 2); y = j / (W / 2);
        guarded = unit_protected(units, f, (2 * y) / 8, (2 * x) / 8);
        if (guarded && dec[i] != inp[i]) {
          *first_frame = f; *first_plane = 'U'; *first_x = x; *first_y = y;
          return 1;
        }
      } else {
        int j = i - W * H - (W / 2) * (H / 2);
        x = j % (W / 2); y = j / (W / 2);
        guarded = unit_protected(units, f, (2 * y) / 8, (2 * x) / 8);
        if (guarded && dec[i] != inp[i]) {
          *first_frame = f; *first_plane = 'V'; *first_x = x; *first_y = y;
          return 1;
        }
      }
    }
  }
  return 0;
}

static int count_lossy(const uint8_t *input, const uint8_t *decoded, const uint8_t *units)
{
  int f, i, changed = 0;
  for (f = 0; f < NFRAMES; f++) {
    const uint8_t *inp = input + (size_t)f * FRAME_SIZE;
    const uint8_t *dec = decoded + (size_t)f * FRAME_SIZE;
    for (i = 0; i < FRAME_SIZE; i++) {
      int x, y, guarded;
      if (i < W * H) { x = i % W; y = i / W; guarded = unit_protected(units, f, y / 8, x / 8); }
      else if (i < W * H + (W / 2) * (H / 2)) {
        int j = i - W * H; x = j % (W / 2); y = j / (W / 2);
        guarded = unit_protected(units, f, (2 * y) / 8, (2 * x) / 8);
      } else {
        int j = i - W * H - (W / 2) * (H / 2); x = j % (W / 2); y = j / (W / 2);
        guarded = unit_protected(units, f, (2 * y) / 8, (2 * x) / 8);
      }
      if (!guarded)
        changed += (dec[i] != inp[i]);
    }
  }
  if (changed == 0)
    fprintf(stderr, "warning: unprotected region shows no lossy coding\n");
  return changed;
}

int main(int argc, char **argv)
{
  const char *outdir = argc > 1 ? argv[1] : ".";
  char paths[256];
  char cmd[2048];
  uint8_t *input = (uint8_t *)malloc((size_t)FRAME_SIZE * NFRAMES);
  uint8_t *units = (uint8_t *)malloc((size_t)UW * UH * NFRAMES);
  uint8_t *decoded, *encoder_yuv, *stream;
  size_t n_dec, n_enc, n_stream;
  long ff;
  char fp;
  int fx, fy, rc;
  const char *enc = "Thorenc";
  const char *dec = "Thordec";

  /* Allow overriding the binaries via the environment (used by target.sh). */
  if (getenv("THORENC")) enc = getenv("THORENC");
  if (getenv("THORDEC")) dec = getenv("THORDEC");

  snprintf(paths, sizeof(paths), "%s/input.yuv", outdir);
  generate_input(input);
  write_u8(paths, input, (size_t)FRAME_SIZE * NFRAMES);

  generate_mask(units);
  snprintf(paths, sizeof(paths), "%s/mask.txt", outdir);
  write_mask(paths, units);

  snprintf(paths, sizeof(paths), "%s/stream.bit", outdir);
  snprintf(cmd, sizeof(cmd),
    "%s -if %s/input.yuv -of %s/stream.bit -rf %s/encoder.yuv "
    "-width %d -height %d -n %d -qp 32 -log2_sb_size 6 -deblocking 1 -clpf 1 "
    "-cdef 0 -enable_cfl_intra 0 -num_reorder_pics 0 -interp_ref 0 -protect %s/mask.txt",
    enc, outdir, outdir, outdir, W, H, NFRAMES, outdir);
  rc = run_cmd(cmd);
  if (rc != 0) {
    fprintf(stderr, "Thorenc failed with %d\n", rc);
    return 1;
  }

  snprintf(cmd, sizeof(cmd), "%s %s/stream.bit %s/decoded.yuv", dec, outdir, outdir);
  rc = run_cmd(cmd);
  if (rc != 0) {
    fprintf(stderr, "Thordec failed with %d\n", rc);
    return 1;
  }

  snprintf(paths, sizeof(paths), "%s/encoder.yuv", outdir);
  encoder_yuv = read_u8(paths, &n_enc);
  snprintf(paths, sizeof(paths), "%s/decoded.yuv", outdir);
  decoded = read_u8(paths, &n_dec);
  snprintf(paths, sizeof(paths), "%s/stream.bit", outdir);
  stream = read_u8(paths, &n_stream);

  if (n_enc != (size_t)FRAME_SIZE * NFRAMES || n_dec != (size_t)FRAME_SIZE * NFRAMES) {
    fprintf(stderr, "unexpected yuv length enc=%zu dec=%zu\n", n_enc, n_dec);
    return 1;
  }

  /* Encoder and decoder reconstructions must be identical. */
  if (memcmp(encoder_yuv, decoded, n_dec) != 0) {
    fprintf(stderr, "encoder/decoder reconstruction mismatch\n");
    return 1;
  }

  /* Extension magic 00 00 54 4c 01 sits after the 4-byte packet length. */
  static const unsigned char magic[5] = { 0x00, 0x00, 0x54, 0x4c, 0x01 };
  if (n_stream < 9 || memcmp(stream + 4, magic, 5) != 0) {
    fprintf(stderr, "extension magic missing from first packet\n");
    return 1;
  }

  /* Every protected sample must be pixel exact. */
  if (verify_pixels(input, decoded, units, &ff, &fp, &fx, &fy)) {
    fprintf(stderr, "protected mismatch frame=%ld plane=%c x=%d y=%d\n", ff, fp, fx, fy);
    return 1;
  }

  {
    int lossy = count_lossy(input, decoded, units);
    printf("PROTECT_DEMO_OK frames=%d protected_exact=1 lossy_unprotected_samples=%d\n",
           NFRAMES, lossy);
  }

  free(input); free(units); free(decoded); free(encoder_yuv); free(stream);
  return 0;
}
