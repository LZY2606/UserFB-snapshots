#include "../tests/sp_switch_cases.c"

int task_check(int value, const char *expr, const char *file, int line)
{ (void)value;(void)expr;(void)file;(void)line; return value; }

static void write_file(const char *path, const void *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); exit(2); }
    fwrite(data, 1, n, f); fclose(f);
}

static void dump_ours(const char *path, const unsigned char *buf, size_t len)
{
    DecResult r = run_stream(buf, len, NULL);
    if (r.fatal) { printf("OURS %s fatal=%u\n", path, r.fatal); exit(3); }
    FILE *f = fopen(path, "wb");
    int i;
    for (i = 0; i < r.n; ++i) fwrite(r.f[i].data, 1, r.f[i].len, f);
    fclose(f);
    printf("OURS %s frames=%d bytes=%zu\n", path, r.frames,
           (size_t)r.n * 384);
    dr_free(&r);
}

int main(void)
{
    
    /* fixed_model style stream (seed1, QP26/QS28, rich levels, deblock off) */
    {
        Builder b; SpSpec s;
        unsigned char y[256], cb[64], cr[64];
        static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
        ref_pattern_a(y, cb, cr);
        fill_rich_levels(yl, cdc, cac, 1);
        sp_spec_default(&s);
        s.refY = y; s.refCb = cb; s.refCr = cr;
        s.yl = yl; s.cdc = cdc; s.cac = cac; s.cbp = 47;
        s.disableDeblock = 1; s.qpBase = 26; s.qsBase = 28;
        b_init(&b);
        int rc = build_sp_stream(&b, &s);
        printf("fixed build rc=%d len=%zu\n", rc, b.s.len);
        write_file(".task-build/ref/oracle/fixed.264", b.s.b, b.s.len);
        dump_ours(".task-build/ref/oracle/fixed.ours.yuv", b.s.b, b.s.len);
    }
    /* convergence pair (seed2, QP25/QS31, compensated levels) */
    {
        unsigned char yA[256], cbA[64], crA[64];
        unsigned char yB[256], cbB[64], crB[64];
        static int ylA[16][16], cdcA[2][4], cacA[8][15];
        static int ylB[16][16], cdcB[2][4], cacB[8][15];
        ref_pattern_a(yA, cbA, crA);
        ref_pattern_b(yB, cbB, crB);
        fill_rich_levels(ylA, cdcA, cacA, 2);
        build_pair_levels(yA, cbA, crA, yB, cbB, crB,
                          25, 31, 0, ylA, cdcA, cacA, ylB, cdcB, cacB);
        Builder bA, bB; SpSpec sA, sB;
        sp_spec_default(&sA); sp_spec_default(&sB);
        sA.refY = yA; sA.refCb = cbA; sA.refCr = crA;
        sB.refY = yB; sB.refCb = cbB; sB.refCr = crB;
        sA.qpBase = sB.qpBase = 25; sA.qsBase = sB.qsBase = 31;
        sA.yl = ylA; sA.cdc = cdcA; sA.cac = cacA;
        sB.yl = ylB; sB.cdc = cdcB; sB.cac = cacB;
        sA.cbp = sB.cbp = 47; sA.disableDeblock = sB.disableDeblock = 1;
        b_init(&bA); b_init(&bB);
        int rcA = build_sp_stream(&bA, &sA);
        int rcB = build_sp_stream(&bB, &sB);
        printf("conv build rc=%d/%d len=%zu/%zu\n", rcA, rcB, bA.s.len, bB.s.len);
        write_file(".task-build/ref/oracle/convA.264", bA.s.b, bA.s.len);
        write_file(".task-build/ref/oracle/convB.264", bB.s.b, bB.s.len);
        dump_ours(".task-build/ref/oracle/convA.ours.yuv", bA.s.b, bA.s.len);
        dump_ours(".task-build/ref/oracle/convB.ours.yuv", bB.s.b, bB.s.len);
    }
    return 0;
}
