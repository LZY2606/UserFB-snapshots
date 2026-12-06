#include "../tests/sp_switch_cases.c"

int task_check(int value, const char *expr, const char *file, int line)
{ (void)value;(void)expr;(void)file;(void)line; return value; }

static void wf(const char *p, const void *d, size_t n) { FILE *f=fopen(p,"wb"); fwrite(d,1,n,f); fclose(f); }

int main(void)
{
    Builder b; SpSpec s; DecResult r;
    unsigned char refY[256], refCb[64], refCr[64];
    static int yl[16][16]; static int cdc[2][4]; static int cac[8][15];
    ref_pattern_b(refY, refCb, refCr);
    fill_rich_levels(yl, cdc, cac, 4);
    sp_spec_default(&s);
    s.refY = refY; s.refCb = refCb; s.refCr = refCr;
    s.yl = yl; s.cdc = cdc; s.cac = cac; s.cbp = 47;
    s.disableDeblock = 1;
    s.spSwitch = 0;
    s.qpBase = 26; s.qsBase = 30;
    b_init(&b);
    int rc = build_sp_stream(&b, &s);
    printf("branch build rc=%d len=%zu\n", rc, b.s.len);
    wf(".task-build/ref/oracle/branch0.264", b.s.b, b.s.len);
    r = run_stream(b.s.b, b.s.len, NULL);
    printf("ours fatal=%u frames=%d\n", r.fatal, r.frames);
    FILE *f = fopen(".task-build/ref/oracle/branch0.ours.yuv","wb");
    for (int i=0;i<r.n;++i) fwrite(r.f[i].data,1,r.f[i].len,f);
    fclose(f); dr_free(&r);
    return 0;
}
