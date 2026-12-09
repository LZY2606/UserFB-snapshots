/*
 * qpack-replay -- feed a QPACK offline-interop capture through the decoder.
 *
 * Input is the intermediate format produced by interop-encode: a sequence
 * of records, each a 64-bit big-endian stream ID, a 32-bit big-endian
 * length and that many bytes.  Stream 0 carries encoder stream data; any
 * other stream ID is a complete header block for that request stream.
 *
 * Records are processed in file order, as if they arrived on one
 * connection.  Decoded header lists are printed to stdout as
 *
 *     # stream <id>
 *     <name>: <value>
 *     ...
 *
 * Any decoder failure is a connection error: "# connection error ..." is
 * printed and the rest of the capture is ignored.  Header blocks still
 * blocked at the end are reported as "# stream <id> blocked".
 *
 * The decoder library is built with an accounting allocator; its
 * allocation statistics go to stderr.
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/queue.h>

#include "lsqpack.h"
#include "lsxpack_header.h"


/* ---- accounting allocator used by lsqpack.c (see Makefile) ---- */

static size_t s_cur, s_peak, s_nalloc;

#define HDR 16

void *
qr_malloc (size_t sz)
{
    unsigned char *p = malloc(sz + HDR);
    if (!p)
        return NULL;
    memcpy(p, &sz, sizeof(sz));
    s_cur += sz;
    if (s_cur > s_peak)
        s_peak = s_cur;
    ++s_nalloc;
    return p + HDR;
}

void
qr_free (void *ptr)
{
    unsigned char *p;
    size_t sz;
    if (!ptr)
        return;
    p = (unsigned char *) ptr - HDR;
    memcpy(&sz, p, sizeof(sz));
    s_cur -= sz;
    free(p);
}

void *
qr_calloc (size_t n, size_t sz)
{
    void *p;
    if (sz && n > (size_t) -1 / sz)
        return NULL;
    p = qr_malloc(n * sz);
    if (p)
        memset(p, 0, n * sz);
    return p;
}

void *
qr_realloc (void *ptr, size_t sz)
{
    unsigned char *p, *np;
    size_t old;
    if (!ptr)
        return qr_malloc(sz);
    p = (unsigned char *) ptr - HDR;
    memcpy(&old, p, sizeof(old));
    np = realloc(p, sz + HDR);
    if (!np)
        return NULL;
    memcpy(np, &sz, sizeof(sz));
    s_cur = s_cur - old + sz;
    if (s_cur > s_peak)
        s_peak = s_cur;
    ++s_nalloc;
    return np + HDR;
}


/* ---- replay ---- */

struct hblock
{
    TAILQ_ENTRY(hblock)     next;
    uint64_t                stream_id;
    size_t                  size, off;
    int                     unblocked;
    struct lsxpack_header   xhdr;
    char                   *out;
    size_t                  out_sz, out_len;
    unsigned char           data[];
};

TAILQ_HEAD(, hblock) s_blocked = TAILQ_HEAD_INITIALIZER(s_blocked);
static struct lsqpack_dec s_dec;
static int s_failed;


static void
out_append (struct hblock *hb, const char *s, size_t n)
{
    if (hb->out_len + n > hb->out_sz)
    {
        hb->out_sz = (hb->out_len + n) * 2 + 64;
        hb->out = realloc(hb->out, hb->out_sz);
        if (!hb->out)
            abort();
    }
    memcpy(hb->out + hb->out_len, s, n);
    hb->out_len += n;
}


static void
unblocked (void *ctx)
{
    ((struct hblock *) ctx)->unblocked = 1;
}


static struct lsxpack_header *
prepare_decode (void *ctx, struct lsxpack_header *xhdr, size_t space)
{
    struct hblock *const hb = ctx;
    char *buf;

    if (space > LSXPACK_MAX_STRLEN)
        return NULL;
    if (xhdr)
    {
        buf = realloc(xhdr->buf, space);
        if (!buf)
            return NULL;
        xhdr->buf = buf;
        xhdr->val_len = space;
        return xhdr;
    }
    buf = malloc(space);
    if (!buf)
        return NULL;
    lsxpack_header_prepare_decode(&hb->xhdr, buf, 0, space);
    return &hb->xhdr;
}


static int
process_header (void *ctx, struct lsxpack_header *xhdr)
{
    struct hblock *const hb = ctx;
    out_append(hb, lsxpack_header_get_name(xhdr), xhdr->name_len);
    out_append(hb, ": ", 2);
    out_append(hb, lsxpack_header_get_value(xhdr), xhdr->val_len);
    out_append(hb, "\n", 1);
    free(xhdr->buf);
    memset(xhdr, 0, sizeof(*xhdr));
    return 0;
}


static const struct lsqpack_dec_hset_if s_hset_if = {
    .dhi_unblocked      = unblocked,
    .dhi_prepare_decode = prepare_decode,
    .dhi_process_header = process_header,
};


static void
hblock_free (struct hblock *hb)
{
    free(hb->xhdr.buf);
    free(hb->out);
    free(hb);
}


/* Returns 0 if done or blocked, -1 on error */
static int
hblock_result (struct hblock *hb, enum lsqpack_read_header_status st,
                                                    const unsigned char *p)
{
    switch (st)
    {
    case LQRHS_DONE:
        printf("# stream %"PRIu64"\n", hb->stream_id);
        if (hb->out_len)
            fwrite(hb->out, 1, hb->out_len, stdout);
        hblock_free(hb);
        return 0;
    case LQRHS_BLOCKED:
        hb->off = (size_t) (p - hb->data);
        TAILQ_INSERT_TAIL(&s_blocked, hb, next);
        return 0;
    default:
        printf("# connection error: header block on stream %"PRIu64"\n",
                                                            hb->stream_id);
        hblock_free(hb);
        return -1;
    }
}


static int
process_unblocked (void)
{
    struct hblock *hb, *next;
    const unsigned char *p;
    enum lsqpack_read_header_status st;

    for (hb = TAILQ_FIRST(&s_blocked); hb; hb = next)
    {
        next = TAILQ_NEXT(hb, next);
        if (!hb->unblocked)
            continue;
        TAILQ_REMOVE(&s_blocked, hb, next);
        hb->unblocked = 0;
        p = hb->data + hb->off;
        st = lsqpack_dec_header_read(&s_dec, hb, &p, hb->size - hb->off,
                                                                NULL, NULL);
        if (0 != hblock_result(hb, st, p))
            return -1;
    }
    return 0;
}


static int
read_be (FILE *in, unsigned nbytes, uint64_t *val)
{
    unsigned char b[8];
    unsigned i;
    if (fread(b, 1, nbytes, in) != nbytes)
        return -1;
    *val = 0;
    for (i = 0; i < nbytes; ++i)
        *val = (*val << 8) | b[i];
    return 0;
}


static void
usage (const char *prog)
{
    fprintf(stderr, "usage: %s [-s table_capacity] [-b max_blocked] "
                                                    "capture.bin\n", prog);
    exit(2);
}


int
main (int argc, char **argv)
{
    unsigned capacity = 4096, max_blocked = 100;
    uint64_t stream_id, size;
    struct hblock *hb;
    unsigned char *enc;
    const unsigned char *p;
    enum lsqpack_read_header_status st;
    FILE *in;
    int opt;

    while (-1 != (opt = getopt(argc, argv, "s:b:h")))
        switch (opt)
        {
        case 's': capacity = (unsigned) atoi(optarg); break;
        case 'b': max_blocked = (unsigned) atoi(optarg); break;
        default: usage(argv[0]);
        }
    if (optind + 1 != argc)
        usage(argv[0]);
    in = fopen(argv[optind], "rb");
    if (!in)
    {
        perror(argv[optind]);
        return 2;
    }

    lsqpack_dec_init(&s_dec, NULL, capacity, max_blocked, &s_hset_if, 0);

    while (!s_failed && 0 == read_be(in, 8, &stream_id))
    {
        if (0 != read_be(in, 4, &size))
        {
            fprintf(stderr, "truncated record header\n");
            return 2;
        }
        if (stream_id == 0)
        {
            enc = malloc(size ? size : 1);
            if (!enc || fread(enc, 1, size, in) != size)
            {
                fprintf(stderr, "truncated record\n");
                return 2;
            }
            if (size && 0 != lsqpack_dec_enc_in(&s_dec, enc, size))
            {
                printf("# connection error: encoder stream\n");
                s_failed = 1;
            }
            free(enc);
            if (!s_failed && 0 != process_unblocked())
                s_failed = 1;
        }
        else
        {
            hb = calloc(1, sizeof(*hb) + size);
            if (!hb || fread(hb->data, 1, size, in) != size)
            {
                fprintf(stderr, "truncated record\n");
                return 2;
            }
            hb->stream_id = stream_id;
            hb->size = size;
            p = hb->data;
            st = lsqpack_dec_header_in(&s_dec, hb, stream_id, size, &p, size,
                                                                NULL, NULL);
            if (0 != hblock_result(hb, st, p))
                s_failed = 1;
        }
    }
    fclose(in);

    while ((hb = TAILQ_FIRST(&s_blocked)))
    {
        TAILQ_REMOVE(&s_blocked, hb, next);
        if (!s_failed)
            printf("# stream %"PRIu64" blocked\n", hb->stream_id);
        hblock_free(hb);
    }

    lsqpack_dec_cleanup(&s_dec);
    fprintf(stderr, "decoder heap: peak %zu bytes, %zu allocations, "
                        "%zu bytes not freed\n", s_peak, s_nalloc, s_cur);
    return s_failed;
}
