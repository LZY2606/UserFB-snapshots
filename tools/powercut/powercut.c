/*
 * powercut: a tiny file-system fault injection shim for crash testing.
 *
 * Load it into a process with DYLD_INSERT_LIBRARIES (macOS) or LD_PRELOAD
 * (Linux). It observes the calls that matter for durability and can kill the
 * process right before one of them, so that a driver can reconstruct what the
 * disk would contain after a power cut at that instant.
 *
 * Environment:
 *   PC_SHADOW    directory where durable snapshots are recorded. When set,
 *                syncs are not forwarded to the disk (only recorded):
 *                  ino_<inode>  file contents as of the last file sync
 *                  len_<inode>  shortest length the file was truncated to
 *                               since its last sync (size changes are
 *                               metadata and may reach the disk early)
 *                  dir_<inode>  "name<TAB>inode" lines as of the last
 *                               directory sync
 *   PC_CRASH_AT  1-based event number; the process _exit(77)s right before
 *                performing that event.
 *   PC_EVENTS    optional file; one line per event: "<n> <kind>".
 *   PC_STATS     optional file; on normal exit, "write_bytes <n>\nevents <n>".
 *
 * Events are: creating opens, ftruncate, file/dir sync, rename, unlink, mkdir.
 * Plain writes are not events, but bytes written to regular files are counted.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

static unsigned long long g_events = 0;
static unsigned long long g_write_bytes = 0;

/* Byte ranges written since the last sync, per inode, so that a sync only has
 * to copy what changed into the shadow store. */
#define MAX_TRACKED 256
static struct {
    unsigned long long ino;
    off_t lo, hi;
    int used;
} g_dirty[MAX_TRACKED];

static void mark_dirty(unsigned long long ino, off_t lo, off_t hi) {
    int free_slot = -1;
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (g_dirty[i].used && g_dirty[i].ino == ino) {
            if (lo < g_dirty[i].lo) g_dirty[i].lo = lo;
            if (hi > g_dirty[i].hi) g_dirty[i].hi = hi;
            return;
        }
        if (!g_dirty[i].used && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return;
    g_dirty[free_slot].used = 1;
    g_dirty[free_slot].ino = ino;
    g_dirty[free_slot].lo = lo;
    g_dirty[free_slot].hi = hi;
}

static int take_dirty(unsigned long long ino, off_t *lo, off_t *hi) {
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (g_dirty[i].used && g_dirty[i].ino == ino) {
            *lo = g_dirty[i].lo;
            *hi = g_dirty[i].hi;
            g_dirty[i].used = 0;
            return 1;
        }
    }
    return 0;
}

static int simulated(void) { return getenv("PC_SHADOW") != NULL; }

#ifdef __APPLE__
#define REAL(name) name
#else
#define REAL(name) real_##name
static ssize_t (*real_write)(int, const void *, size_t);
static ssize_t (*real_pwrite)(int, const void *, size_t, off_t);
static ssize_t (*real_writev)(int, const struct iovec *, int);
static int (*real_open)(const char *, int, ...);
static int (*real_ftruncate)(int, off_t);
static int (*real_fsync)(int);
static int (*real_fdatasync)(int);
static int (*real_rename)(const char *, const char *);
static int (*real_unlink)(const char *);
static int (*real_mkdir)(const char *, mode_t);
static void resolve(void) {
    if (real_write) return;
    real_write = dlsym(RTLD_NEXT, "write");
    real_pwrite = dlsym(RTLD_NEXT, "pwrite64");
    real_writev = dlsym(RTLD_NEXT, "writev");
    real_open = dlsym(RTLD_NEXT, "open64");
    real_ftruncate = dlsym(RTLD_NEXT, "ftruncate64");
    real_fsync = dlsym(RTLD_NEXT, "fsync");
    real_fdatasync = dlsym(RTLD_NEXT, "fdatasync");
    real_rename = dlsym(RTLD_NEXT, "rename");
    real_unlink = dlsym(RTLD_NEXT, "unlink");
    real_mkdir = dlsym(RTLD_NEXT, "mkdir");
}
#endif

static void raw_write_all(int fd, const char *buf, size_t len) {
    while (len > 0) {
#ifdef __APPLE__
        ssize_t n = write(fd, buf, len);
#else
        ssize_t n = real_write(fd, buf, len);
#endif
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return;
        }
        buf += n;
        len -= (size_t)n;
    }
}

static int shadow_open(const char *kind, unsigned long long ino, int truncate) {
    const char *dir = getenv("PC_SHADOW");
    if (!dir) return -1;
    char path[4096];
    snprintf(path, sizeof path, "%s/%s_%llu", dir, kind, ino);
    int flags = O_WRONLY | (truncate ? O_CREAT | O_TRUNC : 0);
    return REAL(open)(path, flags, 0644);
}

static void shadow_remove(const char *kind, unsigned long long ino) {
    const char *dir = getenv("PC_SHADOW");
    if (!dir) return;
    char path[4096];
    snprintf(path, sizeof path, "%s/%s_%llu", dir, kind, ino);
    REAL(unlink)(path);
}

static void shadow_forget(unsigned long long ino) {
    shadow_remove("ino", ino);
    shadow_remove("len", ino);
}

static void record_truncate(int fd, off_t len) {
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || len >= st.st_size) return;
    unsigned long long ino = (unsigned long long)st.st_ino;
    const char *dir = getenv("PC_SHADOW");
    char path[4096];
    snprintf(path, sizeof path, "%s/len_%llu", dir, ino);
    int in = REAL(open)(path, O_RDONLY, 0);
    if (in >= 0) {
        char buf[32] = {0};
        ssize_t n = read(in, buf, sizeof buf - 1);
        close(in);
        if (n > 0 && strtoll(buf, NULL, 10) <= (long long)len) return;
    }
    int out = shadow_open("len", ino, 1);
    if (out < 0) return;
    char line[32];
    int n = snprintf(line, sizeof line, "%lld\n", (long long)len);
    raw_write_all(out, line, (size_t)n);
    close(out);
}

static void event(const char *kind) {
#ifndef __APPLE__
    resolve();
#endif
    g_events++;
    const char *log = getenv("PC_EVENTS");
    if (log) {
        int fd = REAL(open)(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) {
            char line[128];
            int n = snprintf(line, sizeof line, "%llu %s\n", g_events, kind);
            raw_write_all(fd, line, (size_t)n);
            close(fd);
        }
    }
    const char *at = getenv("PC_CRASH_AT");
    if (at && strtoull(at, NULL, 10) == g_events) _exit(77);
}

/* Returns a descriptor the file behind fd can be read through: fd itself, or a
 * fresh read-only one if fd was opened write-only. */
static int readable_fd(int fd) {
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0 || (fl & O_ACCMODE) != O_WRONLY) return fd;
    char path[4096];
#ifdef __APPLE__
    if (fcntl(fd, F_GETPATH, path) != 0) return -1;
#else
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, sizeof path - 1);
    if (n <= 0) return -1;
    path[n] = 0;
#endif
    return REAL(open)(path, O_RDONLY, 0);
}

static void snapshot_fd(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) return;
    if (S_ISREG(st.st_mode)) {
        unsigned long long ino = (unsigned long long)st.st_ino;
        off_t lo = 0, hi = st.st_size;
        int have_range = take_dirty(ino, &lo, &hi);
        int out = shadow_open("ino", ino, 0);
        if (out < 0) {
            out = shadow_open("ino", ino, 1);
            lo = 0;
            hi = st.st_size;
        } else if (!have_range) {
            lo = hi = 0;
        }
        if (out < 0) return;
        if (hi > st.st_size) hi = st.st_size;
        int rfd = readable_fd(fd);
        if (rfd < 0) {
            close(out);
            return;
        }
        char buf[65536];
        off_t off = lo;
        while (off < hi) {
            size_t want = (size_t)(hi - off) < sizeof buf ? (size_t)(hi - off) : sizeof buf;
            ssize_t n = pread(rfd, buf, want, off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            const char *p = buf;
            ssize_t left = n;
            off_t woff = off;
            while (left > 0) {
                ssize_t w = REAL(pwrite)(out, p, (size_t)left, woff);
                if (w <= 0) break;
                p += w;
                left -= w;
                woff += w;
            }
            off += n;
        }
        REAL(ftruncate)(out, st.st_size);
        close(out);
        if (rfd != fd) close(rfd);
        shadow_remove("len", ino);
    } else if (S_ISDIR(st.st_mode)) {
        int out = shadow_open("dir", (unsigned long long)st.st_ino, 1);
        if (out < 0) return;
        int dfd = dup(fd);
        DIR *d = dfd >= 0 ? fdopendir(dfd) : NULL;
        if (d) {
            rewinddir(d);
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                struct stat es;
                if (fstatat(fd, e->d_name, &es, AT_SYMLINK_NOFOLLOW) != 0) continue;
                char line[1200];
                int n = snprintf(line, sizeof line, "%s\t%llu\n", e->d_name,
                                 (unsigned long long)es.st_ino);
                raw_write_all(out, line, (size_t)n);
            }
            closedir(d);
        }
        close(out);
    }
}

static void count_write(int fd, off_t start, ssize_t n) {
    if (n <= 0) return;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        g_write_bytes += (unsigned long long)n;
        if (simulated()) mark_dirty((unsigned long long)st.st_ino, start, start + n);
    }
}

static ssize_t pc_write(int fd, const void *buf, size_t len) {
#ifndef __APPLE__
    resolve();
#endif
    off_t start = lseek(fd, 0, SEEK_CUR);
    ssize_t n = REAL(write)(fd, buf, len);
    if (start >= 0) {
        int fl = fcntl(fd, F_GETFL);
        if (fl >= 0 && (fl & O_APPEND)) start = lseek(fd, 0, SEEK_CUR) - (n > 0 ? n : 0);
    }
    count_write(fd, start < 0 ? 0 : start, n);
    return n;
}

static ssize_t pc_pwrite(int fd, const void *buf, size_t len, off_t off) {
#ifndef __APPLE__
    resolve();
#endif
    ssize_t n = REAL(pwrite)(fd, buf, len, off);
    count_write(fd, off, n);
    return n;
}

static ssize_t pc_writev(int fd, const struct iovec *iov, int cnt) {
#ifndef __APPLE__
    resolve();
#endif
    off_t start = lseek(fd, 0, SEEK_CUR);
    ssize_t n = REAL(writev)(fd, iov, cnt);
    count_write(fd, start < 0 ? 0 : start, n);
    return n;
}

static int pc_open(const char *path, int flags, ...) {
#ifndef __APPLE__
    resolve();
#endif
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
        int existed = access(path, F_OK) == 0;
        if (!existed) event("create");
        int fd = REAL(open)(path, flags, mode);
        if (fd >= 0 && !existed) {
            struct stat st;
            if (fstat(fd, &st) == 0) shadow_forget((unsigned long long)st.st_ino);
        }
        return fd;
    }
    return REAL(open)(path, flags);
}

static int pc_ftruncate(int fd, off_t len) {
    event("ftruncate");
    if (simulated()) record_truncate(fd, len);
    return REAL(ftruncate)(fd, len);
}

static int pc_fsync(int fd) {
    event("sync");
    if (simulated()) {
        snapshot_fd(fd);
        return 0;
    }
    return REAL(fsync)(fd);
}

static int pc_rename(const char *from, const char *to) {
    event("rename");
    return REAL(rename)(from, to);
}

static int pc_unlink(const char *path) {
    event("unlink");
    return REAL(unlink)(path);
}

static int pc_mkdir(const char *path, mode_t mode) {
#ifndef __APPLE__
    resolve();
#endif
    if (access(path, F_OK) != 0) event("mkdir");
    return REAL(mkdir)(path, mode);
}

__attribute__((destructor)) static void pc_fini(void) {
    const char *stats = getenv("PC_STATS");
    if (!stats) return;
    int fd = REAL(open)(stats, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    char line[128];
    int n = snprintf(line, sizeof line, "write_bytes %llu\nevents %llu\n", g_write_bytes,
                     g_events);
    raw_write_all(fd, line, (size_t)n);
    close(fd);
}

#ifdef __APPLE__
static int pc_fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    int is_sync = cmd == F_FULLFSYNC
#ifdef F_BARRIERFSYNC
                  || cmd == F_BARRIERFSYNC
#endif
        ;
    if (is_sync) {
        event("sync");
        if (simulated()) {
            snapshot_fd(fd);
            return 0;
        }
    }
    return fcntl(fd, cmd, arg);
}

#define INTERPOSE(replacement, original)                                              \
    __attribute__((used)) static struct {                                           \
        const void *r;                                                              \
        const void *o;                                                              \
    } interpose_##original __attribute__((section("__DATA,__interpose"))) = {       \
        (const void *)(unsigned long)&replacement, (const void *)(unsigned long)&original}

INTERPOSE(pc_write, write);
INTERPOSE(pc_pwrite, pwrite);
INTERPOSE(pc_writev, writev);
INTERPOSE(pc_open, open);
INTERPOSE(pc_ftruncate, ftruncate);
INTERPOSE(pc_fsync, fsync);
INTERPOSE(pc_fcntl, fcntl);
INTERPOSE(pc_rename, rename);
INTERPOSE(pc_unlink, unlink);
INTERPOSE(pc_mkdir, mkdir);
#else
ssize_t write(int fd, const void *b, size_t n) { return pc_write(fd, b, n); }
ssize_t pwrite64(int fd, const void *b, size_t n, off_t o) { return pc_pwrite(fd, b, n, o); }
ssize_t pwrite(int fd, const void *b, size_t n, off_t o) { return pc_pwrite(fd, b, n, o); }
ssize_t writev(int fd, const struct iovec *v, int c) { return pc_writev(fd, v, c); }
int open64(const char *p, int f, ...) {
    va_list ap; va_start(ap, f); int m = va_arg(ap, int); va_end(ap);
    return pc_open(p, f, m);
}
int open(const char *p, int f, ...) {
    va_list ap; va_start(ap, f); int m = va_arg(ap, int); va_end(ap);
    return pc_open(p, f, m);
}
int ftruncate64(int fd, off_t l) { return pc_ftruncate(fd, l); }
int ftruncate(int fd, off_t l) { return pc_ftruncate(fd, l); }
int fsync(int fd) { return pc_fsync(fd); }
int fdatasync(int fd) {
    resolve();
    event("sync");
    if (simulated()) {
        snapshot_fd(fd);
        return 0;
    }
    return real_fdatasync(fd);
}
int rename(const char *a, const char *b) { return pc_rename(a, b); }
int unlink(const char *p) { return pc_unlink(p); }
int mkdir(const char *p, mode_t m) { return pc_mkdir(p, m); }
#endif
