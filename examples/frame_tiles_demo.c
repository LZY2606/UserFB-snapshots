/*****************************************************************************
 * examples/frame_tiles_demo.c
 *
 * Minimal public-API consumer for Kvazaar's per-picture vertical tile split
 * mode (frame-tiles).  It encodes at least 12 frames of moving 8-bit 4:2:0
 * texture at 320x192 with the split cycle 0 / 1 / 3 / 2 / 0 (legal for a
 * width of 320 CTU columns: ceil(320/64) == 5), writes the complete Annex-B
 * chunk chain to the path given on the command line and checks the identity
 * of every returned reconstructed/source picture.
 *
 * Build (see task_support/run.sh):
 *   cc -std=c11 -DKVZ_STATIC_LIB -I src \
 *      examples/frame_tiles_demo.c src/frame_tiles.c.o libkvazaar.a \
 *      -lm -pthread -o frame-tiles-demo
 ****************************************************************************/

#include "frame_tiles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEMO_WIDTH 320
#define DEMO_HEIGHT 192
#define DEMO_FRAMES 16

/* Repeated split cycle: 0 = one column tile, positive s splits before CTU
 * column s (s must satisfy 0 <= s < ceil(width/64) = 5). */
static const int SPLIT_CYCLE[] = { 0, 1, 3, 2, 0 };
#define SPLIT_CYCLE_LEN ((int)(sizeof(SPLIT_CYCLE) / sizeof(SPLIT_CYCLE[0])))

static void fill_moving_texture(kvz_picture *pic, int frame)
{
  const int w = pic->width;
  const int h = pic->height;

  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      /* Moving diagonal stripes plus a shifting block so that inter
       * prediction has real motion crossing the tile boundaries. */
      int v = (x * 7 + y * 13 + frame * 29 + ((x * y + frame * 11) % 37)) & 0xff;
      if (((x - frame * 6) & 63) < 6) v = 235;
      if (((y + frame * 4) & 63) < 4) v = 40;
      /* A bright moving rectangle (48x48) travelling across the split. */
      int bx = (frame * 17) % (w - 48);
      int by = (frame * 11) % (h - 48);
      if (x >= bx && x < bx + 48 && y >= by && y < by + 48) {
        v = (uint8_t)(200 + ((x + y + frame) & 31));
      }
      pic->y[(size_t)y * pic->stride + x] = (kvz_pixel)v;
    }
  }

  for (int y = 0; y < pic->height_c; ++y) {
    for (int x = 0; x < pic->width_c; ++x) {
      pic->u[(size_t)y * pic->stride_c + x] =
          (kvz_pixel)(128 + (((x * 3 + y * 5 + frame * 7) & 31) - 16));
      pic->v[(size_t)y * pic->stride_c + x] =
          (kvz_pixel)(128 + (((x * 5 + y * 3 + frame * 13) & 31) - 16));
    }
  }
}

/* Walk the chunk chain, validate it and write every chunk to out.  Returns
 * the number of bytes written, or (unsigned long long)-1 on a broken chain. */
static unsigned long long write_chunk_chain(FILE *out, const kvz_data_chunk *data,
                                           uint32_t announced_len)
{
  unsigned long long counted = 0;
  const kvz_data_chunk *q = data;
  while (q != NULL) {
    if (q->len > KVZ_DATA_CHUNK_SIZE) {
      fprintf(stderr, "demo: chunk len %u exceeds chunk size\n", q->len);
      return (unsigned long long)-1;
    }
    if (fwrite(q->data, 1, q->len, out) != q->len) {
      fprintf(stderr, "demo: short write\n");
      return (unsigned long long)-1;
    }
    counted += q->len;
    q = q->next;
  }
  if (counted != (unsigned long long)announced_len) {
    fprintf(stderr, "demo: chunk chain bytes %llu != announced %u\n",
            counted, announced_len);
    return (unsigned long long)-1;
  }
  return counted;
}

int main(int argc, char **argv)
{
  if (argc != 2) {
    fprintf(stderr, "usage: %s <output.h265>\n", argv[0]);
    return 2;
  }
  const char *out_path = argv[1];

  const kvz_api *api = kvz_api_get(8);
  if (api == NULL) {
    fprintf(stderr, "demo: kvz_api_get(8) failed\n");
    return 1;
  }

  kvz_config *cfg = api->config_alloc();
  if (cfg == NULL || !api->config_init(cfg)) {
    fprintf(stderr, "demo: config alloc/init failed\n");
    return 1;
  }

  /* Start from the fast preset, then pin the supported frame-tiles profile. */
  if (!api->config_parse(cfg, "preset", "ultrafast")) {
    fprintf(stderr, "demo: preset parse failed\n");
    return 1;
  }
  if (!api->config_parse(cfg, "frame-tiles", "1")) {
    fprintf(stderr, "demo: frame-tiles option parse failed\n");
    return 1;
  }

  cfg->width = DEMO_WIDTH;
  cfg->height = DEMO_HEIGHT;
  cfg->frame_tiles = 1;
  cfg->qp = 28;
  cfg->gop_len = 0;
  cfg->intra_period = 0;
  cfg->ref_frames = 1;
  cfg->bipred = 0;
  cfg->tmvp_enable = 1;
  cfg->mv_constraint = KVZ_MV_CONSTRAIN_NONE;
  cfg->slices = KVZ_SLICES_TILES;
  cfg->tiles_width_count = 1;
  cfg->tiles_height_count = 1;
  cfg->tiles_width_split = NULL;
  cfg->tiles_height_split = NULL;
  cfg->wpp = 1;
  cfg->owf = 2;
  cfg->threads = 4;
  cfg->cpuid = 0;
  cfg->rc_algorithm = KVZ_NO_RC;
  cfg->target_bitrate = 0;
  cfg->crf = -1.0;
  cfg->vbv_maxrate = 0;
  cfg->vaq = 0;
  cfg->lookahead = 0;
  cfg->cutree = 0;
  cfg->scenecut = 0;
  cfg->mctf = 0;
  cfg->adaptive_gop = 0;
  cfg->roi.file_path = NULL;
  cfg->source_scan_type = KVZ_INTERLACING_NONE;
  cfg->input_format = KVZ_FORMAT_P420;
  cfg->input_bitdepth = 8;
  cfg->chroma_format = KVZ_CSP_420;
  cfg->enable_logging_output = 0;

  kvz_encoder *enc = api->encoder_open(cfg);
  if (enc == NULL) {
    fprintf(stderr, "demo: encoder_open rejected the configuration\n");
    api->config_destroy(cfg);
    return 1;
  }

  FILE *out = fopen(out_path, "wb");
  if (out == NULL) {
    fprintf(stderr, "demo: cannot open %s for writing\n", out_path);
    api->encoder_close(enc);
    api->config_destroy(cfg);
    return 1;
  }

  unsigned long long total_bytes = 0;
  int frames_out = 0;
  int frames_fed = 0;

  /* Feed the alternating-split sequence. */
  for (int n = 0; n < DEMO_FRAMES; ++n) {
    kvz_picture *pic = api->picture_alloc(DEMO_WIDTH, DEMO_HEIGHT);
    if (pic == NULL) {
      fprintf(stderr, "demo: picture_alloc failed at frame %d\n", n);
      return 1;
    }
    pic->pts = n;
    fill_moving_texture(pic, n);

    const int split = SPLIT_CYCLE[n % SPLIT_CYCLE_LEN];
    if (!kvz_picture_set_tile_split(pic, split)) {
      fprintf(stderr, "demo: illegal split %d at frame %d\n", split, n);
      api->picture_free(pic);
      return 1;
    }

    kvz_data_chunk *data = NULL;
    uint32_t len = 0;
    kvz_picture *rec = NULL, *src = NULL;
    kvz_frame_info info;
    memset(&info, 0, sizeof(info));

    const int ok = api->encoder_encode(enc, pic, &data, &len, &rec, &src, &info);
    /* The encoder has its own copy; release the caller picture immediately. */
    api->picture_free(pic);
    if (!ok) {
      fprintf(stderr, "demo: encoder_encode failed at input frame %d\n", n);
      return 1;
    }
    frames_fed++;

    if (data != NULL || len != 0) {
      unsigned long long written = write_chunk_chain(out, data, len);
      if (written == (unsigned long long)-1) return 1;
      total_bytes += written;

      if (rec == NULL || src == NULL) {
        fprintf(stderr, "demo: frame %d returned bitstream without pictures\n",
                frames_out);
        return 1;
      }
      /* Returned picture identity must match the output order. */
      if (info.poc != frames_out || src->pts != frames_out || rec->pts != frames_out) {
        fprintf(stderr, "demo: identity mismatch at output %d: poc=%d src_pts=%lld rec_pts=%lld\n",
                frames_out, info.poc, (long long)src->pts, (long long)rec->pts);
        return 1;
      }
      /* Frame 0 is the IDR with an empty reference list; every later P
       * frame must reference the immediately previous POC. */
      if (frames_out > 0 &&
          (info.ref_list_len[0] != 1 || info.ref_list[0][0] != frames_out - 1)) {
        fprintf(stderr, "demo: unexpected reference list at output %d (len=%d ref0=%d)\n",
                frames_out, info.ref_list_len[0],
                info.ref_list_len[0] > 0 ? info.ref_list[0][0] : -1);
        return 1;
      }
      frames_out++;

      api->picture_free(src);
      api->picture_free(rec);
      api->chunk_free(data);
    } else {
      if (rec != NULL || src != NULL) {
        fprintf(stderr, "demo: null bitstream but returned pictures\n");
        return 1;
      }
    }
  }

  /* Flush the OWF pipeline until every fed frame is returned. */
  for (;;) {
    kvz_data_chunk *data = NULL;
    uint32_t len = 0;
    kvz_picture *rec = NULL, *src = NULL;
    kvz_frame_info info;
    memset(&info, 0, sizeof(info));

    const int ok = api->encoder_encode(enc, NULL, &data, &len, &rec, &src, &info);
    if (!ok) {
      fprintf(stderr, "demo: flush encoder_encode failed\n");
      return 1;
    }
    if (data == NULL && len == 0 && rec == NULL && src == NULL) break;

    unsigned long long written = write_chunk_chain(out, data, len);
    if (written == (unsigned long long)-1) return 1;
    total_bytes += written;

    if (rec == NULL || src == NULL) {
      fprintf(stderr, "demo: flush returned bitstream without pictures\n");
      return 1;
    }
    if (info.poc != frames_out || src->pts != frames_out || rec->pts != frames_out) {
      fprintf(stderr, "demo: flush identity mismatch at output %d\n", frames_out);
      return 1;
    }
    frames_out++;

    api->picture_free(src);
    api->picture_free(rec);
    api->chunk_free(data);
  }

  if (fclose(out) != 0) {
    fprintf(stderr, "demo: fclose failed\n");
    return 1;
  }
  out = NULL;

  api->encoder_close(enc);
  api->config_destroy(cfg);

  if (frames_fed != DEMO_FRAMES || frames_out != DEMO_FRAMES) {
    fprintf(stderr, "demo: frame count mismatch fed=%d out=%d want=%d\n",
            frames_fed, frames_out, DEMO_FRAMES);
    return 1;
  }
  if (total_bytes == 0) {
    fprintf(stderr, "demo: empty bitstream\n");
    return 1;
  }

  printf("FRAME_TILES_DEMO path=%s frames=%d bytes=%llu split_cycle=0,1,3,2,0 "
         "wpp=1 owf=2 threads=4\n",
         out_path, frames_out, total_bytes);
  return 0;
}
