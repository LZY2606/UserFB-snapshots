// ROAM terrain demo: renders the same heightfield from a near and a far
// camera into <outdir>/near.ppm and <outdir>/far.ppm, showing the persistent
// mesh refining and coarsening between the two views.
//
// Usage: roam <output-dir>
#include "terrain/roam.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDTH 320
#define HEIGHT 240
#define SIDE 129 // 2^7 + 1

static uint32_t pixels[WIDTH*HEIGHT];
static uint32_t depthbuf[WIDTH*HEIGHT];

/* Row-major 4x4 double matrices, clip = M * (x,y,z,1). */

static void mat_mul(double *out, const double *a, const double *b)
{
    double r[16];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double s = 0;
            for (int k = 0; k < 4; ++k) s += a[i*4 + k]*b[k*4 + j];
            r[i*4 + j] = s;
        }
    memcpy(out, r, sizeof(r));
}

static void mat_perspective(double *m, double fovy, double aspect, double zn, double zf)
{
    memset(m, 0, 16*sizeof(*m));
    double f = 1.0/tan(fovy*0.5);
    m[0] = f/aspect;
    m[5] = f;
    m[10] = (zf + zn)/(zn - zf);
    m[11] = 2*zf*zn/(zn - zf);
    m[14] = -1;
}

static void mat_look_at(double *m,
                        double ex, double ey, double ez,
                        double cx, double cy, double cz,
                        double ux, double uy, double uz)
{
    double fx = cx - ex, fy = cy - ey, fz = cz - ez;
    double fl = sqrt(fx*fx + fy*fy + fz*fz);
    fx /= fl; fy /= fl; fz /= fl;
    // s = f x u
    double sx = fy*uz - fz*uy, sy = fz*ux - fx*uz, sz = fx*uy - fy*ux;
    double sl = sqrt(sx*sx + sy*sy + sz*sz);
    sx /= sl; sy /= sl; sz /= sl;
    // u' = s x f
    double vx = sy*fz - sz*fy, vy = sz*fx - sx*fz, vz = sx*fy - sy*fx;
    double r[16] = {
        sx, sy, sz, -(sx*ex + sy*ey + sz*ez),
        vx, vy, vz, -(vx*ex + vy*ey + vz*ez),
        -fx, -fy, -fz, fx*ex + fy*ey + fz*ez,
        0, 0, 0, 1,
    };
    memcpy(m, r, sizeof(r));
}

static void make_camera(double *m, double ex, double ey, double ez,
                        double cx, double cy, double cz)
{
    double proj[16], view[16];
    mat_perspective(proj, 1.1, (double)WIDTH/HEIGHT, 0.05, 10.0);
    mat_look_at(view, ex, ey, ez, cx, cy, cz, 0, 1, 0);
    mat_mul(m, proj, view);
}

static void make_terrain(float *h)
{
    for (unsigned y = 0; y < SIDE; ++y) {
        for (unsigned x = 0; x < SIDE; ++x) {
            double fx = (double)x/(SIDE - 1);
            double fz = (double)y/(SIDE - 1);
            double d1 = (fx - 0.32)*(fx - 0.32) + (fz - 0.36)*(fz - 0.36);
            double d2 = (fx - 0.68)*(fx - 0.68) + (fz - 0.62)*(fz - 0.62);
            double d3 = (fx - 0.55)*(fx - 0.55) + (fz - 0.25)*(fz - 0.25);
            h[y*SIDE + x] = (float)(0.38*exp(-d1/0.012)
                                  + 0.30*exp(-d2/0.006)
                                  + 0.22*exp(-d3/0.004)
                                  + 0.03*sin(fx*40.0)*sin(fz*35.0));
        }
    }
}

static int write_ppm(const char *path, const uint32_t *px, unsigned w, unsigned h)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (unsigned i = 0; i < w*h; ++i) {
        fputc(px[i] & 0xff, f);         // R
        fputc((px[i] >> 8) & 0xff, f);  // G
        fputc((px[i] >> 16) & 0xff, f); // B
    }
    fclose(f);
    return 1;
}

static int render(Olivec_Roam *r, const double *cam, const char *path, const char *tag)
{
    if (!olivec_roam_update(r, cam, WIDTH, HEIGHT, 1.5, 60000)) {
        fprintf(stderr, "ERROR: update failed for %s view\n", tag);
        return 0;
    }
    Olivec_RoamStats st = olivec_roam_stats(r);
    printf("%s: leaves=%zu split_diamonds=%zu merge_diamonds=%zu forced=%zu max_error=%.3f\n",
           tag, st.leaves, st.split_diamonds, st.merge_diamonds, st.forced_splits,
           st.max_error);

    olivec_fill(olivec_canvas(pixels, WIDTH, HEIGHT, WIDTH), 0xff604020u);
    float inf = INFINITY;
    for (int i = 0; i < WIDTH*HEIGHT; ++i) memcpy(depthbuf + i, &inf, 4);
    if (!olivec_roam_draw(r,
                          olivec_canvas(pixels, WIDTH, HEIGHT, WIDTH),
                          olivec_canvas(depthbuf, WIDTH, HEIGHT, WIDTH),
                          0xff2f4f6fu, // low: earthy brown (AABBGGRR)
                          0xfff0f8ffu  // high: bright snow
                          )) {
        fprintf(stderr, "ERROR: draw failed for %s view\n", tag);
        return 0;
    }
    if (!write_ppm(path, pixels, WIDTH, HEIGHT)) {
        fprintf(stderr, "ERROR: could not write %s\n", path);
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <output-dir>\n", argv[0]);
        return 1;
    }
    static float h[SIDE*SIDE];
    make_terrain(h);
    Olivec_Roam *r = olivec_roam_create(SIDE, h);
    if (!r) {
        fprintf(stderr, "ERROR: could not create roam terrain\n");
        return 1;
    }

    double near_cam[16], far_cam[16];
    make_camera(near_cam, 0.30, 0.45, -0.05, 0.36, 0.10, 0.45);
    make_camera(far_cam, 0.5, 1.4, -0.9, 0.5, 0.0, 0.5);

    char path[4096];
    int ok = 1;
    snprintf(path, sizeof(path), "%s/near.ppm", argv[1]);
    ok = ok && render(r, near_cam, path, "near");
    snprintf(path, sizeof(path), "%s/far.ppm", argv[1]);
    ok = ok && render(r, far_cam, path, "far");

    olivec_roam_destroy(r);
    return ok ? 0 : 1;
}
