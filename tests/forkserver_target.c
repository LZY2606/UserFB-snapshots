/*
  Test target for the afl-tmin / afl-analyze -F forkserver backend.

  This is a plain C/POSIX target linked against the real upstream LLVM
  runtime (llvm_mode/afl-llvm-rt.o.c).  It is driven entirely by environment
  variables so the contract tests can manufacture deterministic situations:

    FST_LOG=<path>        Append one line per process init / candidate read /
                          event.  Lines are parseable key=value records and
                          record PID + process identity.
    FST_MODE=replay       One-shot consumer: read the candidate from stdin
                          (fd 0) or from argv[1] (file delivery via -f/@@),
                          log the exact bytes, bump deterministic coverage.
    FST_MODE=crash        Replay, then terminate with SIGSEGV.
    FST_MODE=exitnz       Replay, then _exit(3) (non-zero exit status).
    FST_MODE=hang         Replay, then sleep(30) (deterministic timeout).
    FST_MODE=persist      __AFL_LOOP() persistent loop; one process serves
                          every candidate until it is killed; an input
                          containing "HANG" sleeps in the loop body.
    FST_MODE=defer        Sleep briefly, call __afl_manual_init() (the
                          __AFL_DEFER_FORKSRV path), then replay.
    FST_PROTO=<script>    Speak the raw forkserver protocol on fd 198/199
                          badly, for protocol-error tests.  Used together
                          with __AFL_DEFER_FORKSRV=1 so the runtime
                          constructor does not start its own server.

  No external dependencies are used.
*/

#include "config.h"
#include "types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>

/* Provided by llvm_mode/afl-llvm-rt.o.c. */

extern unsigned char *__afl_area_ptr;

extern int __afl_persistent_loop(unsigned int max_cnt);
extern void __afl_manual_init(void);

#define FST_HEX_CAP 4096   /* Max bytes hex-encoded into a log record. */


/* Append a single formatted line to FST_LOG.  Opening per line with
   O_APPEND keeps records coherent across the several processes that may
   run concurrently in direct-mode comparisons. */

static void fst_log(const char *fmt, ...) {

  const char *path = getenv("FST_LOG");
  char line[8192];
  va_list ap;
  int n, fd;

  if (!path || !*path) return;

  va_start(ap, fmt);
  n = vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);

  if (n < 0) return;
  if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;

  fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
  if (fd < 0) return;

  (void)write(fd, line, (size_t)n);
  (void)close(fd);

}


/* Hex-encode at most FST_HEX_CAP bytes; returns a malloc'd NUL string. */

static char *fst_hex(const unsigned char *data, size_t len) {

  static const char hx[] = "0123456789abcdef";
  size_t n = len < FST_HEX_CAP ? len : FST_HEX_CAP;
  char *out = malloc(n * 2 + 1);
  size_t i;

  if (!out) return NULL;

  for (i = 0; i < n; i++) {

    out[i * 2]     = hx[data[i] >> 4];
    out[i * 2 + 1] = hx[data[i] & 0x0f];

  }

  out[n * 2] = 0;
  return out;

}


static int fst_contains(const unsigned char *hay, size_t hlen,
                        const char *needle) {

  size_t nlen = strlen(needle);
  size_t i;

  if (nlen == 0 || hlen < nlen) return 0;

  for (i = 0; i + nlen <= hlen; i++)
    if (!memcmp(hay + i, needle, nlen)) return 1;

  return 0;

}


/* Read all bytes from fd until EOF (EINTR retried).  Returns a malloc'd
   buffer; *out_len is the exact number of bytes read. */

static unsigned char *read_all(int fd, size_t *out_len) {

  size_t cap = 4096, len = 0;
  unsigned char *buf = malloc(cap);

  *out_len = 0;
  if (!buf) return NULL;

  for (;;) {

    ssize_t n;

    if (len == cap) {

      size_t nc = cap * 2;
      unsigned char *nb = realloc(buf, nc);

      if (!nb) { free(buf); return NULL; }
      buf = nb;
      cap = nc;

    }

    n = read(fd, buf + len, cap - len);

    if (n < 0 && errno == EINTR) continue;
    if (n < 0) { free(buf); return NULL; }
    if (n == 0) break;

    len += (size_t)n;

  }

  *out_len = len;
  return buf;

}


/* Deterministic coverage model: one always-on edge plus edges derived from
   the first byte, the length and the last byte.  The same model is used in
   direct and -F modes, so minimised bytes and analysis reports match. */

static void mark_coverage(const unsigned char *data, size_t len) {

  if (!__afl_area_ptr) return;

  __afl_area_ptr[17]++;
  __afl_area_ptr[128 + (len & 63)]++;

  if (len) {

    __afl_area_ptr[64 + (data[0] & 63)]++;
    __afl_area_ptr[200 + (data[len - 1] & 63)]++;

  }

}


/* Pick the input source: argv[1] if it names a readable file (this is the
   -f / @@ delivery path), otherwise stdin. */

static int open_input(int argc, char **argv, const char **src,
                      const char **path_out) {

  if (argc > 1 && argv[1] && argv[1][0] && access(argv[1], R_OK) == 0) {

    int fd = open(argv[1], O_RDONLY);

    if (fd >= 0) {

      *src = "file";
      *path_out = argv[1];
      return fd;

    }

  }

  *src = "stdin";
  *path_out = NULL;
  return 0;

}


/* Log one candidate observation. */

static void log_read(pid_t pid, const char *src, const char *path,
                     size_t len, const unsigned char *data) {

  char *hex = fst_hex(data, len);

  if (path)
    fst_log("READ pid=%d src=%s path=%s len=%zu data=%s\n",
            (int)pid, src, path, len, hex ? hex : "");
  else
    fst_log("READ pid=%d src=%s len=%zu data=%s\n",
            (int)pid, src, len, hex ? hex : "");

  free(hex);

}


/* One-shot candidate processing for replay/crash/exitnz/hang modes. */

static int run_once(int argc, char **argv, const char *mode) {

  const char *src = "stdin", *path = NULL;
  int fd = open_input(argc, argv, &src, &path);
  size_t len = 0;
  unsigned char *data;

  fst_log("INIT pid=%d mode=%s src=%s\n", (int)getpid(), mode, src);

  if (fd < 0) return 73;

  data = read_all(fd, &len);

  if (fd != 0) close(fd);
  if (!data) return 74;

  log_read(getpid(), src, path, len, data);
  mark_coverage(data, len);

  if (!strcmp(mode, "crash")) {

    fst_log("EVENT pid=%d name=crash\n", (int)getpid());
    free(data);
    kill(getpid(), SIGSEGV);
    _exit(139);

  }

  if (!strcmp(mode, "exitnz")) {

    fst_log("EVENT pid=%d name=exitnz code=3\n", (int)getpid());
    free(data);
    _exit(3);

  }

  if (!strcmp(mode, "hang")) {

    fst_log("EVENT pid=%d name=hang\n", (int)getpid());
    free(data);
    sleep(30);
    _exit(0);

  }

  free(data);
  return 0;

}


/* Persistent loop: main runs once in the reused candidate process; every
   __AFL_LOOP iteration is one candidate resumed at the boundary stop. */

static int run_persistent(int argc, char **argv) {

  fst_log("INIT pid=%d mode=persist\n", (int)getpid());

  while (__afl_persistent_loop(1000000)) {

    const char *src = "stdin", *path = NULL;
    int fd = open_input(argc, argv, &src, &path);
    size_t len = 0;
    unsigned char *data;

    if (fd < 0) return 73;

    data = read_all(fd, &len);

    if (fd != 0) close(fd);
    if (!data) return 74;

    log_read(getpid(), src, path, len, data);
    mark_coverage(data, len);

    if (fst_contains(data, len, "HANG")) {

      fst_log("EVENT pid=%d name=persistent-hang\n", (int)getpid());
      free(data);
      sleep(5); /* The runner's -t deadline kills this round. */
      continue;

    }

    free(data);

  }

  fst_log("EVENT pid=%d name=persistent-exit-loop\n", (int)getpid());
  return 0;

}


/* ---- Deterministic broken forkserver peers (protocol-error tests) ---- */

static int proto_write4(int fd, u32 word) {

  size_t off = 0;
  const unsigned char *p = (const unsigned char *)&word;

  while (off < 4) {

    ssize_t n = write(fd, p + off, 4 - off);

    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    off += (size_t)n;

  }

  return 0;

}


static int proto_read4(int fd, u32 *word) {

  size_t got = 0;
  unsigned char *p = (unsigned char *)word;

  while (got < 4) {

    ssize_t n = read(fd, p + got, 4 - got);

    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    got += (size_t)n;

  }

  return 0;

}


/* Scripted misbehaviour on the real protocol descriptors.  Each script is
   deterministic and exercises one specific failure the runner must report
   instead of treating as a normal target exit. */

static int run_proto(const char *script) {

  int ctl = FORKSRV_FD;
  int st  = FORKSRV_FD + 1;
  u32 cmd;

  fst_log("EVENT pid=%d name=proto script=%s\n", (int)getpid(), script);

  if (!strcmp(script, "hello-eof")) {

    /* Never send the hello; just disappear. */
    _exit(0);

  }

  if (!strcmp(script, "hello-short")) {

    (void)write(st, "\0\0", 2); /* Partial hello frame. */
    _exit(0);

  }

  /* A valid four-byte hello for the remaining scripts. */

  {
    u32 hello = 0;
    if (proto_write4(st, hello) != 0) _exit(2);
  }

  if (proto_read4(ctl, &cmd) != 0) _exit(2);

  if (!strcmp(script, "pid-zero")) {

    (void)proto_write4(st, 0); /* Invalid PID. */
    _exit(0);

  }

  if (!strcmp(script, "pid-short")) {

    u32 pid = (u32)getpid();
    (void)write(st, &pid, 2); /* Truncated PID frame. */
    _exit(0);

  }

  if (!strcmp(script, "status-short")) {

    u32 pid = (u32)getpid();
    u16 partial = 0;

    if (proto_write4(st, pid) != 0) _exit(2);
    (void)write(st, &partial, 2); /* Truncated status frame. */
    _exit(0);

  }

  if (!strcmp(script, "status-eof")) {

    u32 pid = (u32)getpid();
    if (proto_write4(st, pid) != 0) _exit(2);
    /* PID frame sent, then no status frame and EOF. */
    _exit(0);

  }

  _exit(2);

}


int main(int argc, char **argv) {

  const char *proto = getenv("FST_PROTO");
  const char *mode  = getenv("FST_MODE");

  if (proto && *proto) return run_proto(proto);

  if (!mode || !*mode) mode = "replay";

  if (!strcmp(mode, "persist")) return run_persistent(argc, argv);

  if (!strcmp(mode, "defer")) {

    const char *delay = getenv("FST_DEFER_DELAY_MS");

    fst_log("EVENT pid=%d name=defer-pre\n", (int)getpid());

    if (delay && *delay) {

      int ms = atoi(delay);
      if (ms > 0) usleep((useconds_t)ms * 1000);

    }

    /* The runtime constructor was skipped because __AFL_DEFER_FORKSRV is
       set; initialise SHM + forkserver explicitly here.  In the server
       process this call never returns; in each forked candidate it returns
       and run_once() executes the candidate body. */

    __afl_manual_init();
    return run_once(argc, argv, "replay");

  }

  return run_once(argc, argv, mode);

}
