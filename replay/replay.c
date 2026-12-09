/*
 * replay: feed a captured HTTP/1.1 request stream (pipelined requests,
 * Content-Length or chunked bodies) through picohttpparser the way a server
 * would see it from read(2), i.e. cut into arbitrary slices.
 *
 *   replay [-s whole|N|rand:MAX[:SEED]] [-k] FILE...
 *
 *   -s   how the byte stream is sliced (default: whole)
 *   -k   leave trailer fields to the caller instead of letting the chunked
 *        decoder swallow them
 *
 * Output is one line per request plus a summary line per file.  Running the
 * same file with different -s values should print identical request lines.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "picohttpparser.h"

#define MAX_HEADERS 64
#define MAX_HEADER_BYTES (64 * 1024)

struct slicer {
    long fixed; /* 0 = whole */
    long rmax;
    uint64_t rng;
};

static size_t next_slice(struct slicer *s, size_t remaining)
{
    size_t n;
    if (s->rmax > 0) {
        s->rng ^= s->rng << 13;
        s->rng ^= s->rng >> 7;
        s->rng ^= s->rng << 17;
        n = 1 + (size_t)(s->rng % (uint64_t)s->rmax);
    } else if (s->fixed > 0) {
        n = (size_t)s->fixed;
    } else {
        n = remaining;
    }
    return n < remaining ? n : remaining;
}

static uint64_t fnv(uint64_t h, const char *p, size_t n)
{
    for (size_t i = 0; i != n; ++i) {
        h ^= (unsigned char)p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

struct conn {
    /* header accumulation */
    char *hbuf;
    size_t hlen, hcap, prevlen;
    /* body */
    enum { ST_HEAD, ST_LENGTH, ST_CHUNKED, ST_DEAD } st;
    struct phr_chunked_decoder dec;
    size_t clen_left;
    uint64_t body_hash;
    size_t body_len;
    char *dbuf;
    size_t dcap;
    /* current request */
    char reqline[256];
    int keep_trailers;
    size_t ntrailers;
    unsigned long nreq;
    const char *err;
};

static void grow(char **p, size_t *cap, size_t need)
{
    if (*cap >= need)
        return;
    size_t c = *cap ? *cap : 4096;
    while (c < need)
        c *= 2;
    *p = realloc(*p, c);
    if (*p == NULL) {
        perror("realloc");
        exit(2);
    }
    *cap = c;
}

static void finish_request(struct conn *c, const char *kind)
{
    ++c->nreq;
    if (c->keep_trailers)
        printf("%s body=%s len=%zu fnv=%016llx trailers=%zu\n", c->reqline, kind, c->body_len, (unsigned long long)c->body_hash,
               c->ntrailers);
    else
        printf("%s body=%s len=%zu fnv=%016llx\n", c->reqline, kind, c->body_len, (unsigned long long)c->body_hash);
    c->ntrailers = 0;
}

/* returns number of bytes of `p` consumed; sets c->st */
static size_t feed_head(struct conn *c, const char *p, size_t n)
{
    grow(&c->hbuf, &c->hcap, c->hlen + n);
    memcpy(c->hbuf + c->hlen, p, n);
    c->hlen += n;

    const char *method, *path;
    size_t method_len, path_len, num_headers = MAX_HEADERS;
    int minor;
    struct phr_header headers[MAX_HEADERS];
    int r = phr_parse_request(c->hbuf, c->hlen, &method, &method_len, &path, &path_len, &minor, headers, &num_headers, c->prevlen);
    if (r == -2) {
        if (c->hlen > MAX_HEADER_BYTES) {
            c->err = "header-too-large";
            c->st = ST_DEAD;
        }
        c->prevlen = c->hlen;
        return n;
    }
    if (r < 0) {
        c->err = "bad-request";
        c->st = ST_DEAD;
        return n;
    }
    int chunked = 0;
    long long clen = 0;
    for (size_t i = 0; i != num_headers; ++i) {
        if (headers[i].name == NULL)
            continue;
        if (headers[i].name_len == 17 && strncasecmp(headers[i].name, "transfer-encoding", 17) == 0 && headers[i].value_len >= 7 &&
            strncasecmp(headers[i].value + headers[i].value_len - 7, "chunked", 7) == 0)
            chunked = 1;
        else if (headers[i].name_len == 14 && strncasecmp(headers[i].name, "content-length", 14) == 0)
            clen = strtoll(headers[i].value, NULL, 10);
    }
    snprintf(c->reqline, sizeof(c->reqline), "req#%lu %.*s %.*s HTTP/1.%d hdrs=%zu", c->nreq + 1, (int)method_len, method,
             (int)(path_len > 120 ? 120 : path_len), path, minor, num_headers);
    c->body_hash = 0xcbf29ce484222325ULL;
    c->body_len = 0;
    if (chunked) {
        memset(&c->dec, 0, sizeof(c->dec));
        c->dec.consume_trailer = !c->keep_trailers;
        c->st = ST_CHUNKED;
    } else if (clen > 0) {
        c->clen_left = (size_t)clen;
        c->st = ST_LENGTH;
    } else {
        finish_request(c, "none");
        c->st = ST_HEAD;
    }
    /* bytes after the header block belong to the body / next request */
    size_t extra = c->hlen - (size_t)r;
    size_t used = n - extra;
    c->hlen = 0;
    c->prevlen = 0;
    return used;
}

static size_t feed_chunked(struct conn *c, const char *p, size_t n)
{
    grow(&c->dbuf, &c->dcap, n);
    memcpy(c->dbuf, p, n);
    size_t sz = n;
    ssize_t r = phr_decode_chunked(&c->dec, c->dbuf, &sz);
    if (r == -1) {
        c->err = "bad-chunked-body";
        c->st = ST_DEAD;
        return n;
    }
    c->body_hash = fnv(c->body_hash, c->dbuf, sz);
    c->body_len += sz;
    if (r == -2)
        return n;
    /* complete; `r` octets after the decoded data were not consumed */
    size_t left = (size_t)r;
    if (c->keep_trailers) {
        /* trailer section is handed back to us: parse it as a header block */
        struct phr_header th[MAX_HEADERS];
        size_t nth = MAX_HEADERS;
        int tr = phr_parse_headers(c->dbuf + sz, left, th, &nth, 0);
        if (tr == -2) {
            /* keep it simple: trailers must arrive with the last chunk */
            c->err = "split-trailer";
            c->st = ST_DEAD;
            return n;
        }
        if (tr < 0) {
            c->err = "bad-trailer";
            c->st = ST_DEAD;
            return n;
        }
        left -= (size_t)tr;
        c->ntrailers = nth;
    }
    finish_request(c, "chunked");
    c->st = ST_HEAD;
    return n - left;
}

static size_t feed_length(struct conn *c, const char *p, size_t n)
{
    size_t take = n < c->clen_left ? n : c->clen_left;
    c->body_hash = fnv(c->body_hash, p, take);
    c->body_len += take;
    c->clen_left -= take;
    if (c->clen_left == 0) {
        finish_request(c, "length");
        c->st = ST_HEAD;
    }
    return take;
}

static int replay_file(const char *fn, struct slicer sl, int keep_trailers)
{
    FILE *fp = fopen(fn, "rb");
    if (fp == NULL) {
        fprintf(stderr, "%s: %s\n", fn, strerror(errno));
        return 2;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *in = malloc(sz > 0 ? (size_t)sz : 1);
    if (sz > 0 && fread(in, 1, (size_t)sz, fp) != (size_t)sz) {
        fprintf(stderr, "%s: short read\n", fn);
        return 2;
    }
    fclose(fp);

    struct conn c;
    memset(&c, 0, sizeof(c));
    c.keep_trailers = keep_trailers;
    size_t off = 0, total = (size_t)sz, fed = 0;
    while (off < total && c.st != ST_DEAD) {
        size_t n = next_slice(&sl, total - off);
        const char *p = in + off;
        off += n;
        fed = off;
        while (n != 0 && c.st != ST_DEAD) {
            size_t used;
            switch (c.st) {
            case ST_HEAD:
                used = feed_head(&c, p, n);
                break;
            case ST_CHUNKED:
                used = feed_chunked(&c, p, n);
                break;
            case ST_LENGTH:
                used = feed_length(&c, p, n);
                break;
            default:
                used = n;
                break;
            }
            p += used;
            n -= used;
        }
    }
    const char *verdict = c.err ? c.err : (c.st == ST_HEAD && c.hlen == 0 ? "ok" : "incomplete");
    printf("== %s requests=%lu verdict=%s fed=%zu/%zu\n", fn, c.nreq, verdict, fed, total);
    free(in);
    free(c.hbuf);
    free(c.dbuf);
    return 0;
}

int main(int argc, char **argv)
{
    struct slicer sl = {0, 0, 0x9e3779b97f4a7c15ULL};
    int keep_trailers = 0, i;
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            const char *v = argv[++i];
            if (strcmp(v, "whole") == 0) {
                sl.fixed = 0;
                sl.rmax = 0;
            } else if (strncmp(v, "rand:", 5) == 0) {
                char *e;
                sl.rmax = strtol(v + 5, &e, 10);
                if (*e == ':')
                    sl.rng = strtoull(e + 1, NULL, 10) * 0x9e3779b97f4a7c15ULL + 1;
            } else {
                sl.fixed = strtol(v, NULL, 10);
            }
        } else if (strcmp(argv[i], "-k") == 0) {
            keep_trailers = 1;
        } else {
            break;
        }
    }
    if (i == argc) {
        fprintf(stderr, "usage: %s [-s whole|N|rand:MAX[:SEED]] [-k] FILE...\n", argv[0]);
        return 2;
    }
    int rc = 0;
    for (; i < argc; ++i)
        rc |= replay_file(argv[i], sl, keep_trailers);
    return rc;
}
