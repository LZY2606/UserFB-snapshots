/*
 * bwFastStats.c - bulk per-bin statistics with the same results as bw.stats.
 *
 * The original per-bin implementation (bwStats.c) performs, for every bin,
 * an independent R-tree walk and re-reads/re-decompresses every overlapping
 * data block (and, on the zoom path, builds a fresh list of per-record
 * heap structs). Adjacent bins therefore repeatedly pay the same block I/O
 * and allocation cost, which dominates runtime (~tens of microseconds per bin
 * even for very narrow bins).
 *
 * This engine instead performs ONE R-tree query over the whole requested
 * range, streams the overlapping blocks and scatters each record/interval
 * into the bin(s) it overlaps. A small per-handle LRU cache of decompressed
 * blocks lets consecutive calls over the same blocks (batches of nearby
 * regions, or several statistic types on one region) skip I/O entirely.
 *
 * Fidelity: the bin edge formula, overlap predicates (including the zoom
 * getScalar() weighting and the uint32/float evaluation quirks of blockSum
 * and intSum), accumulation order and NaN semantics are reproduced exactly;
 * full-resolution standard deviation additionally reduces compact per-bin
 * interval segments through the original intDev() in bwStats.c, so its bits
 * are identical by construction.
 *
 * Memory is O(nBins + overlapping records) with only a bounded block cache
 * (~2 MiB): the scalar paths keep a few nBins-sized arrays, and the exact-std
 * path uses a compact flat incidence arena plus two streaming passes. This
 * keeps the peak incremental footprint well below the 32 MiB budget for
 * 300k bins on a 30 Mb chromosome.
 */
#include "bigWig.h"
#include "bwCommon.h"
#include "bwValues.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <zlib.h>

/* Reused from bwStats.c (external linkage there). */
double getScalar(uint32_t i_start, uint32_t i_end, uint32_t b_start, uint32_t b_end);

/* Safety ceiling for nBins; no legitimate workload is anywhere near it
 * (the largest required case is 300k bins). Beyond this we behave like an
 * allocation failure in the original implementation. */
#define BW_FAST_MAX_BINS 20000000u

static double fastNaN(void) {
    return strtod("NaN", NULL);
}

/* Exact copy of determineZoomLevel() in bwStats.c. The original takes an
 * int and is called with a double, so the argument is truncated to int here
 * as well before the integer halving. */
static int32_t fastDetermineZoomLevel(const bigWigFile_t *fp, double basesPerBinD) {
    int32_t out = -1;
    int64_t diff;
    uint32_t bestDiff = (uint32_t) -1;
    uint16_t i;
    int basesPerBin = (int) basesPerBinD;

    basesPerBin /= 2;
    for(i = 0; i < fp->hdr->nLevels; i++) {
        diff = (int64_t) basesPerBin - (int64_t) fp->hdr->zoomHdrs->level[i];
        if(diff >= 0 && diff < (int64_t) bestDiff) {
            bestDiff = (uint32_t) diff;
            out = (int32_t) i;
        }
    }
    return out;
}

/* Bin edge k (k in 1..nBins), identical expression to the end2 computation in
 * bwStatsFromFull/bwStatsFromZoom:
 *   end2 = start + ((double)(end-start)*(i+1))/((int) nBins)  with k = i+1 */
static uint32_t binEdge(uint32_t start, uint32_t end, uint32_t nBins, uint32_t k) {
    return (uint32_t) (start + ((double) (end - start) * (double) k) / (double) nBins);
}

/*
 * E[0..nBins] holds the bin edges: E[0] = start, E[i+1] = end of bin i.
 * E is non-decreasing (truncation of a strictly increasing real sequence).
 *
 * For an item spanning [a,b), return the inclusive range of bin indices that
 * can satisfy the strict half-open overlap test (a < E[i+1] && b > E[i]).
 * The caller re-applies the mode-specific inclusion predicate.
 */
static int candidateRange(const uint32_t *E, uint32_t nBins,
                          uint32_t a, uint32_t b,
                          uint32_t *out0, uint32_t *out1) {
    uint32_t lo, hi, mid, i0, i1, k;

    if(b <= E[0] || a >= E[nBins]) return 0;

    /* smallest j in [1,nBins] with E[j] > a  -> first bin i = j-1 */
    lo = 1; hi = nBins;
    while(lo < hi) {
        mid = lo + (hi - lo) / 2;
        if(E[mid] > a) hi = mid;
        else lo = mid + 1;
    }
    i0 = lo - 1;

    /* first k in [0,nBins] with E[k] >= b -> last bin i = k-1 */
    lo = 0; hi = nBins;
    while(lo < hi) {
        mid = lo + (hi - lo) / 2;
        if(E[mid] >= b) hi = mid;
        else lo = mid + 1;
    }
    i1 = lo - 1;

    if(i0 >= nBins) i0 = nBins - 1;
    if(i1 >= nBins) i1 = nBins - 1;
    if(i0 > i1) return 0;
    *out0 = i0;
    *out1 = i1;
    return 1;
}

/* Compact per-bin incidence arena used for the exact std path. Pass 1 counts
 * incidences (cnt); after a prefix sum the flat sa/ea/va arrays are sized to
 * the total and pass 2 fills them at per-bin cursors. Bin structs then point
 * into these flat arrays, so the original intDev() runs without hundreds of
 * thousands of tiny per-bin allocations. */
typedef struct {
    uint32_t *cnt;   /* per-bin incidence counts (count pass) */
    uint32_t *cur;   /* per-bin fill cursors (fill pass) */
    uint32_t *sa;    /* flat start coordinates */
    uint32_t *ea;    /* flat end coordinates */
    float *va;       /* flat values */
} StdArena;

/* Reusable read/decompress buffers for one block stream. */
typedef struct {
    unsigned char *raw;    /* compressed bytes (or raw bytes when uncompressed) */
    size_t rawCap;
    unsigned char *dec;    /* decompressed buffer of fp->hdr->bufSize bytes */
    size_t decCap;
} BlockIO;

static void blockIOCleanup(BlockIO *bio) {
    if(bio->raw) free(bio->raw);
    if(bio->dec) free(bio->dec);
}

/* Read block bi of blocks and decompress it. On success the out buffers point
 * at the parsed bytes (they may alias bio->raw for uncompressed files). */
static int readBlock(bigWigFile_t *fp, const bwOverlapBlock_t *blocks, uint64_t bi,
                     BlockIO *bio, unsigned char **buf, size_t *len) {
    uint64_t diskSize = blocks->size[bi];

    if(bwSetPos(fp, (size_t) blocks->offset[bi]) != 0) return -1;

    if(bio->rawCap < (size_t) diskSize) {
        unsigned char *p = (unsigned char *) realloc(bio->raw, (size_t) diskSize);
        if(!p) return -1;
        bio->raw = p;
        bio->rawCap = (size_t) diskSize;
    }
    if(bwRead(bio->raw, (size_t) diskSize, 1, fp) != 1) return -1;

    if(fp->hdr->bufSize != 0) {
        uLongf decLen = (uLongf) fp->hdr->bufSize;
        if(bio->decCap < (size_t) fp->hdr->bufSize) {
            unsigned char *p = (unsigned char *) malloc((size_t) fp->hdr->bufSize);
            if(!p) return -1;
            bio->dec = p;
            bio->decCap = (size_t) fp->hdr->bufSize;
        }
        if(uncompress(bio->dec, &decLen, bio->raw, (uLong) diskSize) != Z_OK) return -1;
        *buf = bio->dec;
        *len = (size_t) decLen;
    } else {
        *buf = bio->raw;
        *len = (size_t) diskSize;
    }
    return 0;
}

/*
 * Small per-handle LRU cache of decompressed data blocks. Adjacent bin
 * queries (e.g. hundreds of small regions with ~100 bins each, or the same
 * region queried for several statistics) repeatedly touch the same handful of
 * on-disk blocks, and the original per-bin path re-reads/re-inflates them for
 * every bin. 64 slots (at most ~2 MiB of decompressed block bytes) cover the
 * block working set of a multi-Mb region while keeping the memory footprint
 * bounded.
 */
#define BW_FAST_CACHE_SLOTS 64
typedef struct {
    uint64_t offset;
    unsigned char *data;
    size_t len;
    size_t cap;
    uint64_t use;
} FastBlockSlot;
typedef struct {
    FastBlockSlot slot[BW_FAST_CACHE_SLOTS];
    uint64_t tick;
} FastBlockCache;

void bwFastStatsCacheDestroy(void *c) {
    FastBlockCache *cache = (FastBlockCache *) c;
    int i;
    if(!cache) return;
    for(i = 0; i < BW_FAST_CACHE_SLOTS; i++) {
        if(cache->slot[i].data) free(cache->slot[i].data);
    }
    free(cache);
}

static FastBlockCache *bwFastGetCache(bigWigFile_t *fp) {
    FastBlockCache *cache = (FastBlockCache *) fp->fastStatsCache;
    if(!cache) {
        cache = (FastBlockCache *) calloc(1, sizeof(FastBlockCache));
        if(!cache) return NULL;
        fp->fastStatsCache = cache;
    }
    return cache;
}

/* Fetch block bi's parsed bytes, serving from the LRU cache on hit. On a miss
 * the block is read/inflated into bio and a private copy is stored in an LRU
 * slot. Cache allocation failures are non-fatal: the freshly read bytes in bio
 * remain valid for the current parse. */
static int cachedBlock(bigWigFile_t *fp, const bwOverlapBlock_t *blocks, uint64_t bi,
                       BlockIO *bio, FastBlockCache *cache,
                       unsigned char **buf, size_t *len) {
    uint64_t off = blocks->offset[bi];
    int i, hit = -1, empty = -1, lru = 0;
    uint64_t oldest = (uint64_t) -1;

    if(cache) {
        for(i = 0; i < BW_FAST_CACHE_SLOTS; i++) {
            FastBlockSlot *s = &cache->slot[i];
            if(s->data && s->offset == off) { hit = i; break; }
            if(!s->data && empty < 0) empty = i;
            if(s->use < oldest) { oldest = s->use; lru = i; }
        }
        if(hit >= 0) {
            cache->slot[hit].use = ++cache->tick;
            *buf = cache->slot[hit].data;
            *len = cache->slot[hit].len;
            return 0;
        }
    }

    if(readBlock(fp, blocks, bi, bio, buf, len) != 0) return -1;

    if(cache) {
        int idx = (empty >= 0) ? empty : lru;
        FastBlockSlot *s = &cache->slot[idx];
        if(s->cap < *len) {
            unsigned char *p = (unsigned char *) realloc(s->data, *len);
            if(p) {
                s->data = p;
                s->cap = *len;
            }
        }
        if(s->data && s->cap >= *len) {
            memcpy(s->data, *buf, *len);
            s->len = *len;
            s->offset = off;
            s->use = ++cache->tick;
        }
    }
    return 0;
}

/*
 * Stream full-resolution data blocks and scatter bedGraph/variable/fixed-step
 * entries into per-bin accumulators. This mirrors bwGetOverlappingIntervalsCore
 * for parsing and the int* helpers in bwStats.c for accumulation/order.
 *
 * stdPass: 0 = std mean pass (acc=mean array, nb=clipped bases),
 *           1 = std deviation pass (acc=deviation accumulator, meanStd set).
 * For every other type acc is the output array and seen marks non-empty bins.
 */
static int fullStream(bigWigFile_t *fp, const bwOverlapBlock_t *blocks, uint32_t tid,
                      uint32_t gstart, uint32_t gend, uint32_t nBins, const uint32_t *E,
                      enum bwStatsType type, int stdPass,
                      double *acc, uint32_t *nb, uint8_t *seen, const double *meanStd,
                      FastBlockCache *cache, StdArena *arena) {
    BlockIO bio;
    uint64_t bi;
    memset(&bio, 0, sizeof(bio));

    for(bi = 0; bi < blocks->n; bi++) {
        unsigned char *buf;
        size_t bufLen;
        uint32_t *p;
        bwDataHeader_t hdr;
        uint16_t j;
        uint32_t start = 0, end;

        if(cachedBlock(fp, blocks, bi, &bio, cache, &buf, &bufLen) != 0) {
            blockIOCleanup(&bio);
            return -1;
        }

        bwFillDataHdr(&hdr, buf);
        p = (uint32_t *) buf + 6;
        if(hdr.tid != tid) continue;

        if(hdr.type == 3) start = hdr.start - hdr.step;

        for(j = 0; j < hdr.nItems; j++) {
            float value;
            uint32_t s, e;

            switch(hdr.type) {
            case 1: /* bedGraph */
                s = p[0]; p++;
                e = p[0]; p++;
                value = *((float *) p); p++;
                break;
            case 2: /* variable step */
                s = p[0]; p++;
                e = s + hdr.span;
                value = *((float *) p); p++;
                break;
            case 3: /* fixed step */
                start += hdr.step;
                s = start;
                e = start + hdr.span;
                value = *((float *) p); p++;
                break;
            default:
                blockIOCleanup(&bio);
                return -1;
            }

            /* Same global filter as bwGetOverlappingIntervalsCore. */
            if(e <= gstart || s >= gend) continue;

            uint32_t i0, i1;
            if(!candidateRange(E, nBins, s, e, &i0, &i1)) continue;

            double dv = (double) value;
            for(uint32_t i = i0; i <= i1; i++) {
                uint32_t bs = E[i], be = E[i + 1];
                /* Exact per-bin filter used by the core before pushing. */
                if(e <= bs || s >= be) continue;

                if(arena) {
                    /* Exact-std collection into the compact arena: the count
                     * pass only bumps cnt; the fill pass writes flat arrays. */
                    if(arena->sa == NULL) {
                        arena->cnt[i]++;
                    } else {
                        uint32_t pos = arena->cur[i]++;
                        arena->sa[pos] = s;
                        arena->ea[pos] = e;
                        arena->va[pos] = value;
                    }
                    continue;
                }

                uint32_t su = (s < bs) ? bs : s;
                uint32_t eu = (e > be) ? be : e;
                uint32_t L = eu - su;

                if(type == stdev) {
                    if(stdPass == 0) {
                        /* intMean accumulation order */
                        acc[i] += (double) L * dv;
                        nb[i] += L;
                    } else {
                        /* intDev second loop: L * pow(value-mean, 2.0) */
                        double d = dv - meanStd[i];
                        acc[i] += (double) L * pow(d, 2.0);
                        nb[i] += L;
                    }
                } else if(type == mean) {
                    /* intMean explicitly casts the float value to double, so
                     * the length*value product is evaluated in double. */
                    acc[i] += (double) L * dv;
                    nb[i] += L;
                    if(seen) seen[i] = 1;
                } else if(type == sum) {
                    /* intSum has NO double cast: "(end_use-start_use) *
                     * ints->value[i]" is evaluated in float32 (uint32 * float
                     * -> float), and only the resulting float is promoted when
                     * added to the double accumulator. Reproduce that rounding
                     * exactly, e.g. 25 * float(1.4) == 35.0f. */
                    float prod = (float) L * value;
                    acc[i] += (double) prod;
                    nb[i] += L;
                    if(seen) seen[i] = 1;
                } else if(type == cov) {
                    acc[i] += (double) L;
                    if(seen) seen[i] = 1;
                } else if(type == max) {
                    if(!seen[i]) {
                        acc[i] = dv;
                        seen[i] = 1;
                    } else if(dv > acc[i]) {
                        acc[i] = dv;
                    }
                } else if(type == min) {
                    if(!seen[i]) {
                        acc[i] = dv;
                        seen[i] = 1;
                    } else if(dv < acc[i]) {
                        acc[i] = dv;
                    }
                }
            }
        }
    }

    blockIOCleanup(&bio);
    return 0;
}

/*
 * Stream zoom-level blocks (32-byte records: tid,start,end,nBases,min,max,
 * sum,sumsq as two uint32 + four floats) and scatter them with the same
 * getScalar() overlap weighting and the same block* accumulation formulas.
 */
static int zoomStream(bigWigFile_t *fp, const bwOverlapBlock_t *blocks, uint32_t tid,
                      uint32_t nBins, const uint32_t *E,
                      enum bwStatsType type,
                      double *out, double *zC, double *zSq, uint8_t *seen,
                      FastBlockCache *cache) {
    BlockIO bio;
    uint64_t bi;
    memset(&bio, 0, sizeof(bio));

    for(bi = 0; bi < blocks->n; bi++) {
        unsigned char *buf;
        size_t bufLen;
        uint32_t *p;
        size_t off = 0;

        if(cachedBlock(fp, blocks, bi, &bio, cache, &buf, &bufLen) != 0) {
            blockIOCleanup(&bio);
            return -1;
        }

        p = (uint32_t *) buf;
        while(off + 32 <= bufLen) {
            uint32_t vtid = p[0];
            uint32_t vs = p[1];
            uint32_t ve = p[2];
            uint32_t nBase = p[3];
            float fmin = ((float *) p)[4];
            float fmax = ((float *) p)[5];
            float fsum = ((float *) p)[6];
            float fssq = ((float *) p)[7];
            (void) fmin;

            off += 32;
            p += 8;

            /* Same tid handling / early break as getVals(). */
            if(vtid != tid) {
                if(vtid > tid) break;
                continue;
            }

            uint32_t i0, i1;
            if(!candidateRange(E, nBins, vs, ve, &i0, &i1)) continue;

            double dsum = (double) fsum;
            double dmax = (double) fmax;
            double dnb = (double) nBase;

            for(uint32_t i = i0; i <= i1; i++) {
                uint32_t bs = E[i], be = E[i + 1];

                /* The exact inclusion predicate from getVals(). */
                if(!((bs <= vs && be > vs) || (bs < ve && bs >= vs))) continue;

                double scalar = getScalar(bs, be, vs, ve);

                switch(type) {
                case mean:
                    /* blockMean */
                    out[i] += dsum * scalar;
                    zC[i] += dnb * scalar;
                    break;
                case stdev:
                    /* blockDev: mean accumulator is the weighted sum */
                    out[i] += dsum * scalar;
                    zC[i] += dnb * scalar;
                    zSq[i] += (double) fssq * scalar;
                    break;
                case max:
                    /* blockMax */
                    if(!seen[i]) {
                        out[i] = dmax;
                        seen[i] = 1;
                    } else if(dmax > out[i]) {
                        out[i] = dmax;
                    }
                    break;
                case min:
                    /* blockMin */
                    {
                        double dmin = (double) fmin;
                        if(!seen[i]) {
                            out[i] = dmin;
                            seen[i] = 1;
                        } else if(dmin < out[i]) {
                            out[i] = dmin;
                        }
                    }
                    break;
                case cov:
                    /* blockCoverage */
                    out[i] += dnb * scalar;
                    break;
                case sum: {
                    /* blockSum declares `uint32_t sizeUse` (NOT double): the
                     * scalar double is truncated to an integer (scalar is in
                     * [0,1], so this is 0 for partial overlaps and 1 for full
                     * ones), and the expression
                     *   (v->sum * sizeUse) / v->nBases
                     * is evaluated in float32 (float * uint32 -> float, then
                     * float / uint32 -> float); only the resulting float is
                     * added to the double accumulator. Reproduce all of it. */
                    uint32_t sizeUse = (uint32_t) scalar;
                    if(sizeUse > nBase) sizeUse = nBase;
                    float term = (fsum * (float) sizeUse) / (float) nBase;
                    out[i] += (double) term;
                    break;
                }
                default:
                    blockIOCleanup(&bio);
                    return -1;
                }
            }
        }
    }

    blockIOCleanup(&bio);
    return 0;
}

double *bwFastStats(bigWigFile_t *fp, const char *chrom, uint32_t start, uint32_t end,
                    uint32_t nBins, enum bwStatsType type, int exact) {
    uint32_t tid;
    uint32_t *E = NULL;
    double *out = NULL;
    uint32_t *nb = NULL;
    uint8_t *seen = NULL;
    double *zC = NULL, *zSq = NULL, *meanArr = NULL;
    bwOverlapBlock_t *blocks = NULL;
    StdArena stdAr;
    int useZoom = 0;
    int rc;

    memset(&stdAr, 0, sizeof(stdAr));

    if(!fp || !chrom || nBins == 0 || nBins > BW_FAST_MAX_BINS || end <= start) return NULL;
    if(type != mean && type != stdev && type != max && type != min &&
       type != cov && type != sum) return NULL;

    tid = bwGetTid(fp, chrom);
    if(tid == (uint32_t) -1) return NULL;

    /* Per-handle LRU block cache (owned by the file handle, freed in bwClose).
     * NULL is tolerated if allocation fails: calls then bypass the cache. */
    FastBlockCache *cache = bwFastGetCache(fp);

    E = (uint32_t *) malloc(((size_t) nBins + 1) * sizeof(uint32_t));
    if(!E) goto error;
    E[0] = start;
    for(uint32_t k = 1; k <= nBins; k++) E[k] = binEdge(start, end, nBins, k);

    out = (double *) calloc(nBins, sizeof(double));
    if(!out) goto error;

    if(!exact) {
        int32_t level = fastDetermineZoomLevel(fp, ((double) (end - start)) / (double) nBins);
        if(level >= 0) useZoom = 1;
        /* level == -1: fall through to the full-resolution engine, exactly
         * like bwStats() does via bwStatsFromFull(). */
        if(useZoom) {
            bwRTree_t *idx = fp->hdr->zoomHdrs->idx[level];
            if(!idx) {
                idx = bwReadIndex(fp, fp->hdr->zoomHdrs->indexOffset[level]);
                if(!idx) goto error;
                fp->hdr->zoomHdrs->idx[level] = idx;
            }
            blocks = walkRTreeNodes(fp, idx->root, tid, start, end);
            if(!blocks) goto error;

            if(type == mean || type == stdev) {
                zC = (double *) calloc(nBins, sizeof(double));
                if(!zC) goto error;
            }
            if(type == stdev) {
                zSq = (double *) calloc(nBins, sizeof(double));
                if(!zSq) goto error;
            }
            if(type == max || type == min) {
                seen = (uint8_t *) calloc(nBins, sizeof(uint8_t));
                if(!seen) goto error;
            }

            rc = zoomStream(fp, blocks, tid, nBins, E, type, out, zC, zSq, seen, cache);
            destroyBWOverlapBlock(blocks);
            blocks = NULL;
            if(rc != 0) goto error;

            for(uint32_t i = 0; i < nBins; i++) {
                switch(type) {
                case mean:
                    if(zC[i] == 0.0) out[i] = fastNaN();
                    else out[i] = out[i] / zC[i];
                    break;
                case stdev: {
                    /* Verbatim blockDev() finalization. */
                    double coverage = zC[i];
                    double m = out[i];
                    double ssq = zSq[i];
                    double diff;
                    if(coverage <= 1.0) {
                        out[i] = fastNaN();
                        break;
                    }
                    diff = ssq - m * m / coverage;
                    if(coverage > 1.0) diff /= coverage - 1.0;
                    if(fabs(diff) > 1e-8) out[i] = sqrt(diff);
                    else out[i] = 0.0;
                    break;
                }
                case max:
                case min:
                    if(!seen[i]) out[i] = fastNaN();
                    break;
                case cov: {
                    double width = (double) (E[i + 1] - E[i]);
                    if(out[i] == 0.0) out[i] = fastNaN();
                    else out[i] = out[i] / width;
                    break;
                }
                case sum:
                    if(out[i] == 0.0) out[i] = fastNaN();
                    break;
                }
            }
        }
    }

    if(!useZoom) {
        /* Full-resolution path (exact=True, or no usable zoom level). */
        blocks = bwGetOverlappingBlocksByName(fp, chrom, start, end);
        if(!blocks) goto error;

        if(type == stdev) {
            /* Exact std via the original intDev(): two streaming passes build a
             * compact flat incidence arena (O(nBins + incidences) memory, only a
             * handful of allocations). cnt[] holds per-bin incidence counts;
             * cur[] is initialized to the prefix offset and advanced by the fill
             * pass. A single stack bwOverlappingIntervals_t is pointed at each
             * bin's flat segment when calling bwFastExactStdDev. */
            stdAr.cnt = (uint32_t *) calloc(nBins, sizeof(uint32_t));
            if(!stdAr.cnt) goto error;

            rc = fullStream(fp, blocks, tid, start, end, nBins, E, type, 0,
                            NULL, NULL, NULL, NULL, cache, &stdAr);
            if(rc != 0) goto error;

            stdAr.cur = (uint32_t *) malloc(nBins * sizeof(uint32_t));
            if(!stdAr.cur) goto error;
            uint32_t totalInc = 0;
            for(uint32_t i = 0; i < nBins; i++) {
                stdAr.cur[i] = totalInc;
                totalInc += stdAr.cnt[i];
            }

            if(totalInc > 0) {
                stdAr.sa = (uint32_t *) malloc((size_t) totalInc * sizeof(uint32_t));
                stdAr.ea = (uint32_t *) malloc((size_t) totalInc * sizeof(uint32_t));
                stdAr.va = (float *) malloc((size_t) totalInc * sizeof(float));
                if(!stdAr.sa || !stdAr.ea || !stdAr.va) goto error;

                rc = fullStream(fp, blocks, tid, start, end, nBins, E, type, 0,
                                NULL, NULL, NULL, NULL, cache, &stdAr);
                if(rc != 0) goto error;
            }

            for(uint32_t i = 0; i < nBins; i++) {
                bwOverlappingIntervals_t bin;
                uint32_t startOff = stdAr.cur[i] - stdAr.cnt[i];
                memset(&bin, 0, sizeof(bin));
                bin.l = stdAr.cnt[i];
                bin.m = bin.l;
                bin.start = stdAr.sa + startOff;
                bin.end   = stdAr.ea + startOff;
                bin.value = stdAr.va + startOff;
                out[i] = bwFastExactStdDev(&bin, E[i], E[i + 1]);
            }

            free(stdAr.cur); stdAr.cur = NULL;
            free(stdAr.cnt); stdAr.cnt = NULL;
            free(stdAr.sa); stdAr.sa = NULL;
            free(stdAr.ea); stdAr.ea = NULL;
            free(stdAr.va); stdAr.va = NULL;
        } else {
            nb = (uint32_t *) calloc(nBins, sizeof(uint32_t));
            seen = (uint8_t *) calloc(nBins, sizeof(uint8_t));
            if(!nb || !seen) goto error;

            rc = fullStream(fp, blocks, tid, start, end, nBins, E, type, 0,
                            out, nb, seen, NULL, cache, NULL);
            if(rc != 0) goto error;

            for(uint32_t i = 0; i < nBins; i++) {
                switch(type) {
                case mean:
                    if(!seen[i]) out[i] = fastNaN();
                    else out[i] = out[i] / (double) nb[i];
                    break;
                case sum:
                    if(!seen[i]) out[i] = fastNaN();
                    break;
                case cov:
                    if(!seen[i]) out[i] = fastNaN();
                    else out[i] = out[i] / (double) (E[i + 1] - E[i]);
                    break;
                case max:
                case min:
                    if(!seen[i]) out[i] = fastNaN();
                    break;
                default:
                    goto error;
                }
            }

            free(nb); nb = NULL;
            free(seen); seen = NULL;
        }

        destroyBWOverlapBlock(blocks);
        blocks = NULL;
    }

    free(E);
    free(zC);
    free(zSq);
    free(meanArr);
    free(nb);
    free(seen);
    return out;

error:
    if(blocks) destroyBWOverlapBlock(blocks);
    if(stdAr.cnt) free(stdAr.cnt);
    if(stdAr.cur) free(stdAr.cur);
    if(stdAr.sa) free(stdAr.sa);
    if(stdAr.ea) free(stdAr.ea);
    if(stdAr.va) free(stdAr.va);
    if(E) free(E);
    if(out) free(out);
    if(nb) free(nb);
    if(seen) free(seen);
    if(zC) free(zC);
    if(zSq) free(zSq);
    if(meanArr) free(meanArr);
    return NULL;
}
