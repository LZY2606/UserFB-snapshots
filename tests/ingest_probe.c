/*
 * Read a .shp/.shx/.dbf triple the way the upload service does: every shape,
 * then every attribute.  Prints a per-object digest on stdout and a summary
 * (library heap peak, bytes read through SAHooks, errors) on stderr.
 *
 * Library sources are compiled with -include tests/heap_count.h so that
 * their malloc/calloc/realloc/free calls are counted.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "shapefil.h"

extern size_t hq_cur, hq_peak, hq_total, hq_calls;
static long nerr;
static unsigned long long nread;
static SAOffset (*orig_read)(void *, SAOffset, SAOffset, SAFile);

static SAOffset cnt_read(void *p, SAOffset a, SAOffset b, SAFile f)
{
    SAOffset r = orig_read(p, a, b, f);
    nread += (unsigned long long)r * (unsigned long long)a;
    return r;
}
static void err(const char *m) { (void)m; nerr++; }

static uint64_t h;
static void mix(const void *p, size_t n)
{
    const unsigned char *c = p;
    for (size_t i = 0; i < n; i++) { h ^= c[i]; h *= 1099511628211ULL; }
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s <basename>\n", argv[0]); return 2; }
    SAHooks hk;
    SASetupDefaultHooks(&hk);
    hk.Error = err;
    orig_read = hk.FRead;
    hk.FRead = cnt_read;

    int nshp = 0, nnull = 0, ndbf = 0, nbad = 0;
    SHPHandle s = SHPOpenLL(argv[1], "rb", &hk);
    if (!s) printf("SHP open-failed\n");
    else {
        int n, t; double mn[4], mx[4];
        SHPGetInfo(s, &n, &t, mn, mx);
        printf("SHP n=%d type=%d\n", n, t);
        for (int i = 0; i < n; i++) {
            SHPObject *o = SHPReadObject(s, i);
            if (!o) { printf("O %d null\n", i); nnull++; continue; }
            nshp++;
            h = 1469598103934665603ULL;
            mix(&o->nSHPType, 4); mix(&o->nParts, 4); mix(&o->nVertices, 4);
            if (o->nParts) { mix(o->panPartStart, 4 * (size_t)o->nParts); mix(o->panPartType, 4 * (size_t)o->nParts); }
            if (o->nVertices) {
                mix(o->padfX, 8 * (size_t)o->nVertices); mix(o->padfY, 8 * (size_t)o->nVertices);
                if (o->padfZ) mix(o->padfZ, 8 * (size_t)o->nVertices);
                if (o->bMeasureIsUsed && o->padfM) mix(o->padfM, 8 * (size_t)o->nVertices);
            }
            mix(&o->dfXMin, 8); mix(&o->dfYMin, 8); mix(&o->dfXMax, 8); mix(&o->dfYMax, 8);
            printf("O %d t=%d p=%d v=%d m=%d h=%016llx\n", i, o->nSHPType, o->nParts, o->nVertices,
                   o->bMeasureIsUsed, (unsigned long long)h);
            SHPDestroyObject(o);
        }
        SHPClose(s);
    }
    DBFHandle d = DBFOpenLL(argv[1], "rb", &hk);
    if (!d) printf("DBF open-failed\n");
    else {
        int nr = DBFGetRecordCount(d), nf = DBFGetFieldCount(d);
        printf("DBF n=%d f=%d\n", nr, nf);
        for (int f = 0; f < nf; f++) {
            char nm[12]; int w, dc;
            DBFFieldType ft = DBFGetFieldInfo(d, f, nm, &w, &dc);
            printf("F %d %s %d %d %d\n", f, nm, ft, w, dc);
        }
        for (int r = 0; r < nr; r++) {
            int bad = 0;
            h = 1469598103934665603ULL;
            for (int f = 0; f < nf; f++) {
                const char *v = DBFReadStringAttribute(d, r, f);
                if (!v) { bad++; continue; }
                mix(v, strlen(v) + 1);
            }
            if (bad) nbad++; else ndbf++;
            printf("R %d del=%d bad=%d h=%016llx\n", r, DBFIsRecordDeleted(d, r), bad, (unsigned long long)h);
        }
        DBFClose(d);
    }
    fprintf(stderr, "shapes=%d null=%d records=%d bad=%d errors=%ld heap_peak=%zu bytes_read=%llu\n",
            nshp, nnull, ndbf, nbad, nerr, hq_peak, nread);
    return 0;
}
