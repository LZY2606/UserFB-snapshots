#include "dat.h"
#include <stdint.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <stdarg.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>

static int  readrec(File*, Job *, int*);   // Walver 8 (sealed, buffered)
static int  readrec7(File*, Job *, int*);  // Walver 7 (legacy)
static int  readrec5(File*, Job *, int*);
static int  readfull(File*, void*, int, int*, char*);
static int  rreadfull(File*, void*, int, int*, char*);
static void warnpos(File*, int, char*, ...)
__attribute__((format(printf, 3, 4)));
static void warnposr(File*, int, char*, ...)
__attribute__((format(printf, 3, 4)));

FAlloc *falloc = &rawfalloc;

enum
{
    Walver5 = 5
};

// Seal slots inside Jobrec padding (see dat.h).  These offsets are stable for
// the native LP64 layout used by every build that reads these logs.
enum
{
    SealRecOff  = 12, // CRC of the record framing + Jobrec (seal slots zeroed)
    SealBodyOff = 36  // CRC of the job body
};

static uint32
crc32_update(uint32 crc, const void *buf, size_t len)
{
    static uint32 tab[256];
    static int init = 0;
    const unsigned char *p = buf;
    size_t i;

    if (!init) {
        for (uint32 n = 0; n < 256; n++) {
            uint32 c = n;
            int k;
            for (k = 0; k < 8; k++)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            tab[n] = c;
        }
        init = 1;
    }

    crc ^= 0xFFFFFFFFu;
    for (i = 0; i < len; i++)
        crc = tab[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

static uint32
seal_load(const Jobrec *r, int off)
{
    uint32 v;
    memcpy(&v, (const char *)r + off, sizeof v);
    return v;
}

static void
seal_store(Jobrec *r, int off, uint32 v)
{
    memcpy((char *)r + off, &v, sizeof v);
}

// Fill the two seal slots of r.  namelen/name describe the record header that
// precedes the Jobrec; body/body_len describe the trailing job body (NULL for
// short records).  The prefix CRC is computed with both seal slots zeroed, so
// the reader can reproduce it after extracting the stored seals.
static void
jobrec_seal(Jobrec *r, int namelen, const char *name,
            const void *body, int body_len)
{
    uint32 crc;

    seal_store(r, SealRecOff, 0);
    seal_store(r, SealBodyOff, 0);

    crc = crc32_update(0, &namelen, sizeof(namelen));
    if (namelen > 0 && name)
        crc = crc32_update(crc, name, (size_t)namelen);
    crc = crc32_update(crc, r, sizeof(*r));
    seal_store(r, SealRecOff, crc);

    if (body && body_len > 0)
        seal_store(r, SealBodyOff, crc32_update(0, body, (size_t)body_len));
}

// ---------------------------------------------------------------------------
// Recovery-only buffered reader.  The log files are preallocated with zero
// padding, so a torn tail can still satisfy a plain read(); the v8 seals are
// what detects it.  Buffering also turns the many small field reads into a
// handful of syscalls during replay.
#define RBUF_SIZE (64 << 10)

static int
rfill(File *f)
{
    ssize_t r;

    if (!f->rbuf) {
        f->rbuf = malloc(RBUF_SIZE);
        if (!f->rbuf) return -1;
        f->rcap = RBUF_SIZE;
    }
    r = read(f->fd, f->rbuf, f->rcap);
    if (r < 0) return -1;
    f->rlen = (size_t)r;
    f->rpos = 0;
    return 0;
}

// Like read(2): returns the number of bytes copied (0 at EOF), or -1 on error.
static int
rread(File *f, void *dst, int n)
{
    char *out = dst;
    int got = 0;

    while (got < n) {
        if (f->rpos >= f->rlen) {
            if (rfill(f) < 0) return -1;
            if (f->rlen == 0) break;
        }
        size_t avail = f->rlen - f->rpos;
        int take = n - got;
        if ((size_t)take > avail) take = (int)avail;
        memcpy(out + got, f->rbuf + f->rpos, (size_t)take);
        f->rpos += (size_t)take;
        got += take;
        f->roff += take;
    }
    return got;
}

static void
rbuf_free(File *f)
{
    free(f->rbuf);
    f->rbuf = NULL;
    f->rlen = f->rpos = f->rcap = 0;
}

static int
rreadfull(File *f, void *c, int n, int *err, char *desc)
{
    int r = rread(f, c, n);
    if (r == -1) {
        twarn("read");
        warnposr(f, 0, "error reading %s", desc);
        *err = 1;
        return 0;
    }
    if (r != n) {
        warnposr(f, -r, "unexpected EOF reading %d bytes (got %d): %s", n, r, desc);
        *err = 1;
        return 0;
    }
    return r;
}

static void
warnposr(File *f, int adj, char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "%s:%" PRId64 ": ", f->path, f->roff + adj);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

// ---------------------------------------------------------------------------
// Recovery-only tube name cache.  tube_find() is a linear scan over all tubes
// with a 201-byte compare per full record; with tens of thousands of records
// and hundreds of tubes that dominates replay CPU.  The cache keeps an extra
// reference on each tube it returns so a tube whose jobs are all deleted
// during replay cannot be freed while a later record still names it.
struct TCacheEntry {
    uint32 hash;
    Tube  *t;
    char   name[MAX_TUBE_NAME_LEN];
};

struct TCache {
    size_t cap;
    size_t len;
    struct TCacheEntry *e;
};

static uint32
tcache_hash(const char *s)
{
    uint32 h = 2166136261u;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

void
tcache_init(Wal *w)
{
    struct TCache *c = calloc(1, sizeof(*c));
    if (!c) return;
    c->cap = 1024;
    c->e = calloc(c->cap, sizeof(*c->e));
    if (!c->e) {
        free(c);
        return;
    }
    w->tcache = c;
}

static void
tcache_rehash(struct TCache *c, size_t ncap)
{
    struct TCacheEntry *old = c->e;
    size_t ocap = c->cap, i;
    c->e = calloc(ncap, sizeof(*c->e));
    if (!c->e) {
        c->e = old; // keep the old table; lookups still work
        return;
    }
    c->cap = ncap;
    c->len = 0;
    for (i = 0; i < ocap; i++) {
        if (!old[i].t) continue;
        uint32 h = old[i].hash;
        size_t k = h & (ncap - 1);
        while (c->e[k].t) k = (k + 1) & (ncap - 1);
        c->e[k] = old[i];
        c->len++;
    }
    free(old);
}

Tube *
tcache_get(Wal *w, const char *name)
{
    struct TCache *c = w->tcache;
    uint32 h;
    size_t mask, i;

    if (!c || !c->e)
        return tube_find_or_make(name);

    if (c->len * 10 >= c->cap * 7)
        tcache_rehash(c, c->cap * 2);

    h = tcache_hash(name);
    mask = c->cap - 1;
    i = h & mask;
    for (;;) {
        struct TCacheEntry *e = &c->e[i];
        if (!e->t) {
            Tube *t = tube_find_or_make(name);
            if (!t) return NULL;
            tube_iref(t); // cache reference, released by tcache_free
            e->hash = h;
            e->t = t;
            strncpy(e->name, name, MAX_TUBE_NAME_LEN - 1);
            e->name[MAX_TUBE_NAME_LEN - 1] = '\0';
            c->len++;
            return t;
        }
        if (e->hash == h && strncmp(e->name, name, MAX_TUBE_NAME_LEN) == 0)
            return e->t;
        i = (i + 1) & mask;
    }
}

void
tcache_free(Wal *w)
{
    struct TCache *c = w->tcache;
    size_t i;
    if (!c) return;
    for (i = 0; i < c->cap; i++) {
        if (c->e[i].t)
            tube_dref(c->e[i].t);
    }
    free(c->e);
    free(c);
    w->tcache = NULL;
}


typedef struct Jobrec5 Jobrec5;

struct Jobrec5 {
    uint64 id;
    uint32 pri;
    uint64 delay; // usec
    uint64 ttr; // usec
    int32  body_size;
    uint64 created_at; // usec
    uint64 deadline_at; // usec
    uint32 reserve_ct;
    uint32 timeout_ct;
    uint32 release_ct;
    uint32 bury_ct;
    uint32 kick_ct;
    byte   state;

    char pad[1];
};

enum
{
	Jobrec5size = offsetof(Jobrec5, pad)
};

// rawfalloc allocates disk space of len bytes.
// It expects fd's offset to be 0; may also reset fd's offset to 0.
// Returns 0 on success, and a positive errno otherwise.
int
rawfalloc(int fd, int len)
{
    // We do not use ftruncate() because it might extend the file
    // with a sequence of null bytes or a hole.
    // posix_fallocate() is not portable enough, might fail for NFS.
    static char buf[4096] = {0};
    int i, w;

    for (i = 0; i < len; i += w) {
        w = write(fd, buf, sizeof buf);
        if (w == -1)
            return errno;
    }
    lseek(fd, 0, 0);            // do not care if this fails
    return 0;
}

void
fileincref(File *f)
{
    if (!f) return;
    f->refs++;
}


void
filedecref(File *f)
{
    if (!f) return;
    f->refs--;
    if (f->refs < 1) {
        walgc(f->w);
    }
}


void
fileaddjob(File *f, Job *j)
{
    Job *h;

    h = &f->jlist;
    if (!h->fprev) h->fprev = h;
    j->file = f;
    j->fprev = h->fprev;
    j->fnext = h;
    h->fprev->fnext = j;
    h->fprev = j;
    fileincref(f);
}


void
filermjob(File *f, Job *j)
{
    if (!f) return;
    if (f != j->file) return;
    j->fnext->fprev = j->fprev;
    j->fprev->fnext = j->fnext;
    j->fnext = 0;
    j->fprev = 0;
    j->file = NULL;
    f->w->alive -= j->walused;
    j->walused = 0;
    filedecref(f);
}


// Fileread reads jobs from f->path into list.
// It returns 0 on success, or 1 if any errors occurred.
int
fileread(File *f, Job *list)
{
    int err = 0, v;

    if (!readfull(f, &v, sizeof(v), &err, "version")) {
        return err;
    }
    switch (v) {
    case Walver:
        fileincref(f);
        while (readrec(f, list, &err));
        rbuf_free(f);
        filedecref(f);
        return err;
    case Walver7:
        fileincref(f);
        while (readrec7(f, list, &err));
        filedecref(f);
        return err;
    case Walver5:
        fileincref(f);
        while (readrec5(f, list, &err));
        filedecref(f);
        return err;
    }

    warnx("%s: unknown version: %d", f->path, v);
    return 1;
}


// Readrec reads one Walver 8 record.  Framing is identical to Walver 7 but
// the Jobrec padding carries CRC32 seals (see jobrec_seal).  A record whose
// seal does not validate is a torn tail: parsing of this file stops and the
// incomplete record is discarded, so a crash can never leave a zero-padded
// body or a mis-parsed state in the recovered state.
static int
readrec(File *f, Job *l, int *err)
{
    int r, sz = 0;
    int namelen;
    Jobrec jr;
    Job *j;
    Tube *t;
    char tubename[MAX_TUBE_NAME_LEN];
    uint32 stored_rec, stored_body, calc;
    size_t rec_off;

    rec_off = (size_t)f->roff;

    r = rread(f, &namelen, sizeof(namelen));
    if (r == -1) {
        twarn("read");
        warnposr(f, 0, "error");
        *err = 1;
        return 0;
    }
    if (r != sizeof(namelen)) {
        return 0; // clean EOF at a record boundary
    }
    sz += r;
    if (namelen >= MAX_TUBE_NAME_LEN) {
        warnposr(f, -r, "namelen %d exceeds maximum of %d", namelen, MAX_TUBE_NAME_LEN - 1);
        *err = 1;
        return 0;
    }
    if (namelen < 0) {
        warnposr(f, -r, "namelen %d is negative", namelen);
        *err = 1;
        return 0;
    }

    if (namelen) {
        r = rreadfull(f, tubename, namelen, err, "tube name");
        if (!r) return 0;
        sz += r;
    }
    tubename[namelen] = '\0';

    r = rreadfull(f, &jr, sizeof(jr), err, "job struct");
    if (!r) return 0;
    sz += r;

    // are we reading trailing zeroes?
    if (!jr.id) return 0;

    // Validate the record seal before any lookup or state mutation, so a torn
    // Jobrec whose state byte reads as Invalid cannot delete a live job.
    stored_rec  = seal_load(&jr, SealRecOff);
    stored_body = seal_load(&jr, SealBodyOff);
    seal_store(&jr, SealRecOff, 0);
    seal_store(&jr, SealBodyOff, 0);
    calc = crc32_update(0, &namelen, sizeof(namelen));
    if (namelen)
        calc = crc32_update(calc, tubename, (size_t)namelen);
    calc = crc32_update(calc, &jr, sizeof(jr));
    if (calc != stored_rec) {
        warnx("%s: torn or corrupt v8 record near byte %zu (job %" PRIu64
              "); stopping replay of this file", f->path, rec_off, jr.id);
        return 0;
    }

    j = job_find(jr.id);
    if (!(j || namelen)) {
        // A short record without a preceding full record: the full record was
        // in a file that has been deleted, so this update is obsolete.
        return 1;
    }

    switch (jr.state) {
    case Reserved:
        jr.state = Ready;
        /* Falls through */
    case Ready:
    case Buried:
    case Delayed:
        break;
    case Invalid:
        if (j) {
            job_list_remove(j);
            filermjob(j->file, j);
            job_free(j);
        }
        return 1;
    default:
        warnposr(f, -r, "unknown job state %d for job %" PRIu64, jr.state, jr.id);
        *err = 1;
        return 0;
    }

    if (!j) {
        if ((size_t)jr.body_size > job_data_size_limit) {
            warnposr(f, -r, "job %" PRIu64 " is too big (%" PRId32 " > %zu)",
                     jr.id, jr.body_size, job_data_size_limit);
            *err = 1;
            return 0;
        }
        t = tcache_get(f->w, tubename);
        if (!t) {
            *err = 1;
            return 0;
        }
        j = make_job_with_id(jr.pri, jr.delay, jr.ttr, jr.body_size, t, jr.id);
        if (!j) {
            twarnx("OOM");
            *err = 1;
            return 0;
        }
        job_list_reset(j);
        j->r = jr;
        job_list_insert(l, j);

        if (namelen) {
            r = rreadfull(f, j->body, j->r.body_size, err, "job body");
            if (!r) goto v8_tail_discard;
            sz += r;
            if (crc32_update(0, j->body, (size_t)j->r.body_size) != stored_body) {
                warnx("%s: torn body for job %" PRIu64 "; discarding incomplete record",
                      f->path, jr.id);
                goto v8_tail_discard;
            }
            // full record; move the file pointer association onto this file
            filermjob(j->file, j);
            fileaddjob(f, j);
        }
        j->walused += sz;
        f->w->alive += sz;
        return 1;
    }

    // Existing job: this is a migrated/rewritten full record (or a short
    // update).  For a full record verify the body into a temporary buffer
    // before overwriting the good body already recovered from an earlier
    // file, so a torn migration can never corrupt the live job.
    if (namelen) {
        char *tmp;

        if (jr.body_size != j->r.body_size) {
            warnposr(f, -r, "job %" PRIu64 " size changed", j->r.id);
            warnposr(f, -r, "was %d, now %d", j->r.body_size, jr.body_size);
            *err = 1;
            return 0;
        }
        tmp = malloc((size_t)jr.body_size ? (size_t)jr.body_size : 1);
        if (!tmp) {
            twarnx("OOM");
            *err = 1;
            return 0;
        }
        r = rreadfull(f, tmp, jr.body_size, err, "job body");
        if (!r) {
            free(tmp);
            return 0;
        }
        sz += r;
        if (crc32_update(0, tmp, (size_t)jr.body_size) != stored_body) {
            free(tmp);
            warnx("%s: torn migrated body for job %" PRIu64
                  "; keeping the previously recovered record", f->path, jr.id);
            return 0;
        }
        memcpy(j->body, tmp, (size_t)jr.body_size);
        free(tmp);

        j->r = jr;
        job_list_insert(l, j);
        filermjob(j->file, j);
        fileaddjob(f, j);
    } else {
        j->r = jr;
        job_list_insert(l, j);
    }

    j->walused += sz;
    f->w->alive += sz;
    return 1;

v8_tail_discard:
    job_list_remove(j);
    filermjob(j->file, j);
    job_free(j);
    return 0;
}

// Readrec7 reads a Walver 7 record from f->fd into linked list l.
// It is the original parser, kept so binlog directories written by the
// pre-hardening version load unchanged.
// If an error occurs, it sets *err to 1.
// Readrec7 returns the number of records read, either 1 or 0.
static int
readrec7(File *f, Job *l, int *err)
{
    int r, sz = 0;
    int namelen;
    Jobrec jr;
    Job *j;
    Tube *t;
    char tubename[MAX_TUBE_NAME_LEN];

    r = read(f->fd, &namelen, sizeof(int));
    if (r == -1) {
        twarn("read");
        warnpos(f, 0, "error");
        *err = 1;
        return 0;
    }
    if (r != sizeof(int)) {
        return 0;
    }
    sz += r;
    if (namelen >= MAX_TUBE_NAME_LEN) {
        warnpos(f, -r, "namelen %d exceeds maximum of %d", namelen, MAX_TUBE_NAME_LEN - 1);
        *err = 1;
        return 0;
    }

    if (namelen < 0) {
        warnpos(f, -r, "namelen %d is negative", namelen);
        *err = 1;
        return 0;
    }

    if (namelen) {
        r = readfull(f, tubename, namelen, err, "tube name");
        if (!r) {
            return 0;
        }
        sz += r;
    }
    tubename[namelen] = '\0';

    r = readfull(f, &jr, sizeof(Jobrec), err, "job struct");
    if (!r) {
        return 0;
    }
    sz += r;

    // are we reading trailing zeroes?
    if (!jr.id) return 0;

    j = job_find(jr.id);
    if (!(j || namelen)) {
        // We read a short record without having seen a
        // full record for this job, so the full record
        // was in an earlier file that has been deleted.
        // Therefore the job itself has either been
        // deleted or migrated; either way, this record
        // should be ignored.
        return 1;
    }

    switch (jr.state) {
    case Reserved:
        jr.state = Ready;
        /* Falls through */
    case Ready:
    case Buried:
    case Delayed:
        if (!j) {
            if ((size_t)jr.body_size > job_data_size_limit) {
                warnpos(f, -r, "job %"PRIu64" is too big (%"PRId32" > %zu)",
                        jr.id,
                        jr.body_size,
                        job_data_size_limit);
                goto Error;
            }
            t = tube_find_or_make(tubename);
            j = make_job_with_id(jr.pri, jr.delay, jr.ttr, jr.body_size,
                                 t, jr.id);
            job_list_reset(j);
            j->r.created_at = jr.created_at;
        }
        j->r = jr;
        job_list_insert(l, j);

        // full record; read the job body
        if (namelen) {
            if (jr.body_size != j->r.body_size) {
                warnpos(f, -r, "job %"PRIu64" size changed", j->r.id);
                warnpos(f, -r, "was %d, now %d", j->r.body_size, jr.body_size);
                goto Error;
            }
            r = readfull(f, j->body, j->r.body_size, err, "job body");
            if (!r) {
                goto Error;
            }
            sz += r;

            // since this is a full record, we can move
            // the file pointer and decref the old
            // file, if any
            filermjob(j->file, j);
            fileaddjob(f, j);
        }
        j->walused += sz;
        f->w->alive += sz;

        return 1;
    case Invalid:
        if (j) {
            job_list_remove(j);
            filermjob(j->file, j);
            job_free(j);
        }
        return 1;
    }

Error:
    *err = 1;
    if (j) {
        job_list_remove(j);
        filermjob(j->file, j);
        job_free(j);
    }
    return 0;
}


// Readrec5 is like readrec, but it reads a record in "version 5"
// of the log format.
static int
readrec5(File *f, Job *l, int *err)
{
    int r, sz = 0;
    size_t namelen;
    Jobrec5 jr;
    Job *j;
    Tube *t;
    char tubename[MAX_TUBE_NAME_LEN];

    r = read(f->fd, &namelen, sizeof(namelen));
    if (r == -1) {
        twarn("read");
        warnpos(f, 0, "error");
        *err = 1;
        return 0;
    }
    if (r != sizeof(namelen)) {
        return 0;
    }
    sz += r;
    if (namelen >= MAX_TUBE_NAME_LEN) {
        warnpos(f, -r, "namelen %zu exceeds maximum of %d", namelen, MAX_TUBE_NAME_LEN - 1);
        *err = 1;
        return 0;
    }

    if (namelen) {
        r = readfull(f, tubename, namelen, err, "v5 tube name");
        if (!r) {
            return 0;
        }
        sz += r;
    }
    tubename[namelen] = '\0';

    r = readfull(f, &jr, Jobrec5size, err, "v5 job struct");
    if (!r) {
        return 0;
    }
    sz += r;

    // are we reading trailing zeroes?
    if (!jr.id) return 0;

    j = job_find(jr.id);
    if (!(j || namelen)) {
        // We read a short record without having seen a
        // full record for this job, so the full record
        // was in an eariler file that has been deleted.
        // Therefore the job itself has either been
        // deleted or migrated; either way, this record
        // should be ignored.
        return 1;
    }

    switch (jr.state) {
    case Reserved:
        jr.state = Ready;
        /* Falls through */
    case Ready:
    case Buried:
    case Delayed:
        if (!j) {
            if ((size_t)jr.body_size > job_data_size_limit) {
                warnpos(f, -r, "job %"PRIu64" is too big (%"PRId32" > %zu)",
                        jr.id,
                        jr.body_size,
                        job_data_size_limit);
                goto Error;
            }
            t = tube_find_or_make(tubename);
            j = make_job_with_id(jr.pri, jr.delay, jr.ttr, jr.body_size,
                                 t, jr.id);
            job_list_reset(j);
        }
        j->r.id = jr.id;
        j->r.pri = jr.pri;
        j->r.delay = jr.delay * 1000; // us => ns
        j->r.ttr = jr.ttr * 1000; // us => ns
        j->r.body_size = jr.body_size;
        j->r.created_at = jr.created_at * 1000; // us => ns
        j->r.deadline_at = jr.deadline_at * 1000; // us => ns
        j->r.reserve_ct = jr.reserve_ct;
        j->r.timeout_ct = jr.timeout_ct;
        j->r.release_ct = jr.release_ct;
        j->r.bury_ct = jr.bury_ct;
        j->r.kick_ct = jr.kick_ct;
        j->r.state = jr.state;
        job_list_insert(l, j);

        // full record; read the job body
        if (namelen) {
            if (jr.body_size != j->r.body_size) {
                warnpos(f, -r, "job %"PRIu64" size changed", j->r.id);
                warnpos(f, -r, "was %"PRId32", now %"PRId32, j->r.body_size, jr.body_size);
                goto Error;
            }
            r = readfull(f, j->body, j->r.body_size, err, "v5 job body");
            if (!r) {
                goto Error;
            }
            sz += r;

            // since this is a full record, we can move
            // the file pointer and decref the old
            // file, if any
            filermjob(j->file, j);
            fileaddjob(f, j);
        }
        j->walused += sz;
        f->w->alive += sz;

        return 1;
    case Invalid:
        if (j) {
            job_list_remove(j);
            filermjob(j->file, j);
            job_free(j);
        }
        return 1;
    }

Error:
    *err = 1;
    if (j) {
        job_list_remove(j);
        filermjob(j->file, j);
        job_free(j);
    }
    return 0;
}


static int
readfull(File *f, void *c, int n, int *err, char *desc)
{
    int r;

    r = read(f->fd, c, n);
    if (r == -1) {
        twarn("read");
        warnpos(f, 0, "error reading %s", desc);
        *err = 1;
        return 0;
    }
    if (r != n) {
        warnpos(f, -r, "unexpected EOF reading %d bytes (got %d): %s", n, r, desc);
        *err = 1;
        return 0;
    }
    return r;
}

static void
warnpos(File *f, int adj, char *fmt, ...)
{
    int off;
    va_list ap;

    off = lseek(f->fd, 0, SEEK_CUR);
    fprintf(stderr, "%s:%d: ", f->path, off+adj);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}


// Opens f for writing, writes a header, and initializes
// f->free and f->resv.
// Sets f->iswopen if successful.
void
filewopen(File *f)
{
    int fd, r;
    int n;
    int ver = Walver;

    fd = open(f->path, O_WRONLY|O_CREAT, 0400);
    if (fd < 0) {
        twarn("open %s", f->path);
        return;
    }

    r = falloc(fd, f->w->filesize);
    if (r) {
        if (close(fd) == -1)
            twarn("close");
        errno = r;
        twarn("falloc %s", f->path);
        r = unlink(f->path);
        if (r) {
            twarn("unlink %s", f->path);
        }
        return;
    }

    n = write(fd, &ver, sizeof(int));
    if (n < 0 || (size_t)n < sizeof(int)) {
        twarn("write %s", f->path);
        if (close(fd) == -1)
            twarn("close");
        return;
    }

    f->fd = fd;
    f->iswopen = 1;
    fileincref(f);
    f->free = f->w->filesize - n;
    f->resv = 0;
}


static int
filewrite(File *f, Job *j, void *buf, int len)
{
    int r;

    r = write(f->fd, buf, len);
    if (r != len) {
        twarn("write");
        return 0;
    }

    f->w->resv -= r;
    f->resv -= r;
    j->walresv -= r;
    j->walused += r;
    f->w->alive += r;
    return 1;
}


int
filewrjobshort(File *f, Job *j)
{
    int r, nl;

    nl = 0; // name len 0 indicates short record
    jobrec_seal(&j->r, nl, NULL, NULL, 0);
    r = filewrite(f, j, &nl, sizeof nl) &&
        filewrite(f, j, &j->r, sizeof j->r);
    if (!r) return 0;

    if (j->r.state == Invalid) {
        filermjob(j->file, j);
    }

    return r;
}

// Writes a full job record (namelen + tube name + Jobrec + body) without
// touching the job's File linkage.  Used by crash-safe migration: the
// replacement record must be on disk before the old file's job linkage is
// removed (which may unlink the old segment).
int
filewrjobfullraw(File *f, Job *j)
{
    int nl;

    nl = strlen(j->tube->name);
    jobrec_seal(&j->r, nl, j->tube->name, j->body, j->r.body_size);
    return
        filewrite(f, j, &nl, sizeof nl) &&
        filewrite(f, j, j->tube->name, nl) &&
        filewrite(f, j, &j->r, sizeof j->r) &&
        filewrite(f, j, j->body, j->r.body_size);
}

int
filewrjobfull(File *f, Job *j)
{
    fileaddjob(f, j);
    return filewrjobfullraw(f, j);
}


void
filewclose(File *f)
{
    if (!f) return;
    if (!f->iswopen) return;
    if (f->free) {
        errno = 0;
        if (ftruncate(f->fd, f->w->filesize - f->free) != 0) {
            twarn("ftruncate");
        }
    }
    if (close(f->fd) == -1)
        twarn("close");
    f->iswopen = 0;
    filedecref(f);
}


int
fileinit(File *f, Wal *w, int n)
{
    f->w = w;
    f->seq = n;
    f->path = fmtalloc("%s/binlog.%d", w->dir, n);
    return !!f->path;
}


// Adds f to the linked list in w,
// updating w->tail and w->head as necessary.
Wal*
fileadd(File *f, Wal *w)
{
    if (w->tail) {
        w->tail->next = f;
    }
    w->tail = f;
    if (!w->head) {
        w->head = f;
    }
    w->nfile++;
    return w;
}
