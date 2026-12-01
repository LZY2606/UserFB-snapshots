#include <stdio.h>
#include <string.h>
#include "tests/reliability_cases.c"

int task_check(int value, const char *expr, const char *file, int line)
{ (void)value; (void)expr; (void)file; (void)line; return 0; }

static int one_iter(int mvH, int mvV, int it)
{
    rt_base4_t b = rt_make_base4(0);
    size_t vLen;
    unsigned char *vf = rt_build_vector_frame(mvH, mvV, &vLen);
    const unsigned char *nals[16]; size_t lens[16];
    unsigned n = rt_base_nals(&b, vf, vLen, nals, lens);
    rt_run_t run;
    rt_run_init(&run, 1, 1);
    int rc = rt_feed(&run, nals, lens, n);
    printf("iter %d mv=(%d,%d): feed=%d nframes=%u err=%d nstatus=%u\n",
        it, mvH, mvV, rc, (unsigned)run.nframes, run.decodeError,
        (unsigned)run.nstatus);
    if (rc == 0 && run.nframes == 3 && run.enable)
    {
        rt_grid_t g1, want; unsigned mism;
        rt_grid_init(&g1, 4, 4);
        rt_oracle_base4_frame1(&g1, 0);
        rt_grid_init(&want, 4, 4);
        rt_or_taps(&want, &g1, 0, 2, 0, 0, 16, 16, mvH, mvV);
        mism = rt_compare_grid(&run.frames[2], &want, "iter");
        printf("iter %d mism=%u mvread=%d,%d\n", it, mism,
            run.dec->mb[8].mv[0].hor, run.dec->mb[8].mv[0].ver);
        rt_grid_free(&g1); rt_grid_free(&want);
    }
    rt_run_free(&run);
    free(vf);
    rt_base4_free(&b);
    return rc;
}

int main(void)
{
    int i;
    for (i = 0; i < 4; i++)
    {
        if (one_iter(0, 0, i) != 0) { printf("FAILED at iter %d\n", i); return 1; }
    }
    return 0;
}
