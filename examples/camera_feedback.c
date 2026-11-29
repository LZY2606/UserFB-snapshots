/*
 * Camera-compensated feedback example.
 *
 * Drives the real Baltan and Vertigo plugins with Camera Compensation
 * enabled over a moving synthetic texture and writes 40 RGBA frames per
 * plugin (64x48, Baltan first, then Vertigo) into the file named on the
 * command line.  Prints CAMERA_EXAMPLE_OK on success, exits non-zero on
 * any error.
 */

#include "task_support/host.h"
#include "camera_motion.h"

#define EX_W 64
#define EX_H 48
#define EX_FRAMES 40

int main(int argc, char **argv)
{
  const char *paths[] = {".task-build/baltan.so", ".task-build/vertigo.so"};
  uint32_t in[EX_W * EX_H], out[EX_W * EX_H];
  FILE *file;
  int k;

  if (argc < 2) {
    fprintf(stderr, "usage: %s OUTPUT_FILE\n", argv[0]);
    return 1;
  }
  file = fopen(argv[1], "wb");
  if (!file) {
    perror("fopen");
    return 1;
  }

  for (k = 0; k < 2; k++) {
    struct host h;
    f0r_instance_t inst;
    double one = 1.0;
    unsigned f;

    if (!host_open(&h, paths[k])) {
      fclose(file);
      return 1;
    }
    inst = h.create(EX_W, EX_H);
    if (!inst) {
      fprintf(stderr, "construct failed for %s\n", paths[k]);
      host_close(&h);
      fclose(file);
      return 1;
    }
    /* enable Camera Compensation (Baltan: index 0, Vertigo: index 2) */
    h.set(inst, &one, k == 0 ? 0 : 2);

    for (f = 0; f < EX_FRAMES; f++) {
      texture(in, EX_W, EX_H, f);
      h.update(inst, f / 25.0, in, out);
      if (fwrite(out, sizeof(uint32_t), EX_W * EX_H, file) != EX_W * EX_H) {
        fprintf(stderr, "write failed\n");
        h.destroy(inst);
        host_close(&h);
        fclose(file);
        return 1;
      }
    }
    h.destroy(inst);
    host_close(&h);
  }

  if (fclose(file))
    return 1;
  puts("CAMERA_EXAMPLE_OK");
  return 0;
}
