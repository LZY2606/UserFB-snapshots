/*
  Contract cases for the afl-tmin / afl-analyze -F forkserver backend.

  The five functions declared in support/contract-main.c are implemented
  here.  They exercise the REAL process communication path:

    1. test_stdin_replay        - exact stdin replay (short/identical/empty),
                                  deferred __AFL_DEFER_FORKSRV init, plus
                                  end-to-end afl-tmin/afl-analyze -F runs.
    2. test_file_replay         - file delivery via -f + @@ and via a literal
                                  path, including the default @@ temp file.
    3. test_persistent_recovery - persistent __AFL_LOOP() reuse, deterministic
                                  timeout kill, fresh-process recovery, and a
                                  tool-driven persistent run with one PID.
    4. test_feedback_modes      - direct vs -F parity of tmin normal/-e/-B/-x/
                                  AFL_TMIN_EXACT and analyze reports; -F/-Q
                                  must be rejected.
    5. test_protocol_errors     - deterministic broken peers (EOF/short hello,
                                  invalid/short PID, short/EOF status) fail
                                  explicitly through the runner and the tools.

  The runner and the file-backed SHM shim are compiled into this test binary
  directly (the run.sh link line for `contracts` does not list them), so the
  cases can drive afl_tool_runner against the real tests/forkserver_target.c
  target while also spawning the real tool binaries.  All temporary files live
  in one mkdtemp directory removed at exit.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <ctype.h>
#include <ftw.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/types.h>

/* The common backend under test, plus the file-SHM adaptation used by the
   harness on hosts that deny SysV shmat.  These are .c includes so the
   contract binary needs no extra link inputs beyond contract-main.c. */

#include "../afl-tool-runner.c"
#include "../support/file-shm.c"

extern char **environ;

#define CT_MAX_READS 1024
#define CT_DATA_CAP  512

typedef struct {

  int    pid;
  int    is_file;
  char   path[1100];
  size_t len;
  size_t dlen;
  unsigned char data[CT_DATA_CAP];

} ct_read;

static char g_work[PATH_MAX];
static int  g_shm_ready;
static u8  *g_trace;


/* ------------------------------------------------------------------ */
/* Small utilities                                                     */
/* ------------------------------------------------------------------ */

#define CT_CHECK(cond) do {                                                 \
    if (!(cond)) {                                                          \
      fprintf(stderr, "CONTRACT %s: assertion failed at %s:%d: %s\n",        \
              __func__, __FILE__, __LINE__, #cond);                        \
      return 1;                                                            \
    }                                                                       \
  } while (0)

#define CT_CHECK_MSG(cond, ...) do {                                        \
    if (!(cond)) {                                                          \
      fprintf(stderr, "CONTRACT %s: ", __func__);                          \
      fprintf(stderr, __VA_ARGS__);                                        \
      fprintf(stderr, "\n");                                              \
      return 1;                                                            \
    }                                                                       \
  } while (0)


static void ct_path(char *buf, size_t n, const char *name) {

  snprintf(buf, n, "%s/%s", g_work, name);

}


static int ct_remove_tree_cb(const char *fpath, const struct stat *sb,
                            int typeflag, struct FTW *ftwbuf) {

  (void)sb; (void)typeflag; (void)ftwbuf;
  return remove(fpath);

}


static void ct_cleanup(void) {

  if (getenv("FST_CONTRACT_KEEP")) return; /* debugging aid */
  if (g_work[0])
    nftw(g_work, ct_remove_tree_cb, 16, FTW_DEPTH | FTW_PHYS);

}


/* One-time per process: private scratch directory + file-backed SHM map so
   the in-process runner clients can talk to the runtime-linked target. */

static int ct_init(void) {

  const char *tmp = getenv("TMPDIR");
  char tmpl[PATH_MAX];
  char shmdir[PATH_MAX];

  if (g_work[0]) return 0;

  if (!tmp || !*tmp) tmp = "/tmp";

  snprintf(tmpl, sizeof(tmpl), "%s/fst-contract-XXXXXX", tmp);

  if (!mkdtemp(tmpl)) {

    fprintf(stderr, "mkdtemp(%s) failed: %s\n", tmpl, strerror(errno));
    return -1;

  }

  snprintf(g_work, sizeof(g_work), "%s", tmpl);
  snprintf(shmdir, sizeof(shmdir), "%s/shm", g_work);

  if (mkdir(shmdir, 0700) != 0 && errno != EEXIST) {

    fprintf(stderr, "mkdir(%s) failed: %s\n", shmdir, strerror(errno));
    return -1;

  }

  setenv("SHM_ROOT", shmdir, 1);
  atexit(ct_cleanup);

  return 0;

}


static int ct_shm(void) {

  if (g_shm_ready) return 0;

  int id = check_shmget(IPC_PRIVATE, MAP_SIZE, IPC_CREAT | 0600);

  if (id < 0) {

    fprintf(stderr, "check_shmget failed: %s\n", strerror(errno));
    return -1;

  }

  char idstr[32];
  snprintf(idstr, sizeof(idstr), "%d", id);
  setenv(SHM_ENV_VAR, idstr, 1);

  g_trace = (u8 *)check_shmat(id, NULL, 0);

  if (g_trace == (void *)-1 || !g_trace) {

    fprintf(stderr, "check_shmat failed: %s\n", strerror(errno));
    return -1;

  }

  g_shm_ready = 1;
  return 0;

}


static int ct_write_file(const char *path, const void *data, size_t len) {

  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

  if (fd < 0) return -1;

  if (len) {

    size_t off = 0;
    const char *p = (const char *)data;

    while (off < len) {

      ssize_t n = write(fd, p + off, len - off);

      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) { close(fd); return -1; }
      off += (size_t)n;

    }

  }

  if (close(fd) != 0) return -1;
  return 0;

}


static int ct_file_exists(const char *path) {

  struct stat st;
  return stat(path, &st) == 0;

}


static int ct_read_file(const char *path, char **out, size_t *out_len) {

  int fd = open(path, O_RDONLY);
  struct stat st;
  char *buf;
  size_t len = 0, cap;

  if (fd < 0) return -1;
  if (fstat(fd, &st) != 0) { close(fd); return -1; }

  cap = (size_t)st.st_size + 1;
  buf = malloc(cap ? cap : 1);
  if (!buf) { close(fd); return -1; }

  while (len < cap - 1) {

    ssize_t n = read(fd, buf + len, cap - 1 - len);

    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    len += (size_t)n;

  }

  close(fd);
  buf[len] = 0;
  *out = buf;
  if (out_len) *out_len = len;
  return 0;

}


static int ct_files_equal(const char *a, const char *b) {

  char *ba = NULL, *bb = NULL;
  size_t la = 0, lb = 0;
  int eq;

  if (ct_read_file(a, &ba, &la) != 0) return -1;
  if (ct_read_file(b, &bb, &lb) != 0) { free(ba); return -1; }

  eq = (la == lb && memcmp(ba, bb, la) == 0);

  free(ba);
  free(bb);
  return eq ? 1 : 0;

}


/* Spawn a tool binary with stdout+stderr captured to logpath.  The child
   runs in cwd (may be NULL) and inherits the contract environment (which the
   tests configure with setenv). */

typedef struct {

  int exited;
  int code;
  int signaled;
  int sig;

} ct_proc;


static int ct_run_capture(const char *exe, char **args, const char *cwd,
                          const char *logpath, ct_proc *pr) {

  int logfd = open(logpath, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  pid_t pid;

  memset(pr, 0, sizeof(*pr));

  if (logfd < 0) {

    fprintf(stderr, "open log %s: %s\n", logpath, strerror(errno));
    return -1;

  }

  pid = fork();

  if (pid < 0) {

    fprintf(stderr, "fork: %s\n", strerror(errno));
    close(logfd);
    return -1;

  }

  if (pid == 0) {

    int devnull;

    if (cwd && chdir(cwd) != 0) _exit(127);

    devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) { dup2(devnull, 0); if (devnull > 2) close(devnull); }

    dup2(logfd, 1);
    dup2(logfd, 2);
    if (logfd > 2) close(logfd);

    execv(exe, args);
    _exit(127);

  }

  close(logfd);

  int status = 0;
  if (waitpid(pid, &status, 0) < 0) {

    fprintf(stderr, "waitpid: %s\n", strerror(errno));
    return -1;

  }

  if (WIFEXITED(status)) { pr->exited = 1; pr->code = WEXITSTATUS(status); }
  if (WIFSIGNALED(status)) {
    pr->signaled = 1; pr->sig = WTERMSIG(status);
  }

  return 0;

}


static afl_runner *ct_start(const char *target, char **argv,
                            const char *stdin_path, u32 timeout_ms) {

  afl_run_cfg cfg;

  memset(&cfg, 0, sizeof(cfg));
  cfg.target_path  = target;
  cfg.argv         = argv;
  cfg.timeout_ms   = timeout_ms ? timeout_ms : 1000;
  cfg.mem_limit_mb = 0;
  cfg.stdin_path   = stdin_path;
  cfg.active_pid   = NULL;

  return afl_runner_start(&cfg);

}


/* ------------------------------------------------------------------ */
/* Log parsing                                                         */
/* ------------------------------------------------------------------ */

static int ct_hex_nibble(int c) {

  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;

}


static int ct_parse_reads(const char *path, ct_read *out, int max, int *n) {

  char *buf = NULL;
  size_t len = 0;
  char *line, *save = NULL;
  int count = 0;

  *n = 0;

  if (ct_read_file(path, &buf, &len) != 0) return -1;

  for (line = strtok_r(buf, "\n", &save); line;
       line = strtok_r(NULL, "\n", &save)) {

    char *p;

    if (strncmp(line, "READ ", 5) != 0) continue;
    if (count >= max) break;

    ct_read *r = &out[count];
    memset(r, 0, sizeof(*r));

    p = strstr(line, "pid=");
    if (p) r->pid = atoi(p + 4);

    p = strstr(line, "src=");
    if (p)
      r->is_file = (strncmp(p + 4, "file", 4) == 0);

    p = strstr(line, "path=");
    if (p) {

      const char *s = p + 5;
      const char *end = strstr(s, " len=");
      size_t pl = end ? (size_t)(end - s) : strlen(s);

      if (pl >= sizeof(r->path)) pl = sizeof(r->path) - 1;
      memcpy(r->path, s, pl);
      r->path[pl] = 0;

    }

    p = strstr(line, "len=");
    if (p) r->len = (size_t)atoi(p + 4);

    p = strstr(line, "data=");
    if (p) {

      const char *h = p + 5;
      size_t i = 0;

      while (h[i] && h[i] != '\r' && h[i] != '\n' &&
             i / 2 < CT_DATA_CAP) {

        int hi = ct_hex_nibble((unsigned char)h[i]);
        int lo = ct_hex_nibble((unsigned char)h[i + 1]);

        if (hi < 0 || lo < 0) break;

        r->data[i / 2] = (unsigned char)((hi << 4) | lo);
        r->dlen++;
        i += 2;

      }

    }

    /* The logged length is authoritative; the hex decoder may cap. */
    if (r->dlen > r->len) r->dlen = r->len;

    count++;

  }

  free(buf);
  *n = count;
  return 0;

}


static int ct_parse_init_pids(const char *path, int *pids, int max) {

  char *buf = NULL;
  size_t len = 0;
  char *line, *save = NULL;
  int count = 0;

  if (ct_read_file(path, &buf, &len) != 0) return -1;

  for (line = strtok_r(buf, "\n", &save); line;
       line = strtok_r(NULL, "\n", &save)) {

    if (strncmp(line, "INIT pid=", 9) == 0 && count < max)
      pids[count++] = atoi(line + 9);

  }

  free(buf);
  return count;

}


static int ct_log_has(const char *path, const char *needle) {

  char *buf = NULL;
  size_t len = 0;
  int found;

  if (ct_read_file(path, &buf, &len) != 0) return 0;

  found = strstr(buf, needle) != NULL;
  free(buf);
  return found;

}


/* Compare the first nwant parsed reads (starting at first) against the
   expected byte strings.  Returns 0 on match, nonzero otherwise. */

static int ct_check_seq(ct_read *rs, int nr, int first,
                        const char **want, int nwant) {

  int i;

  for (i = 0; i < nwant; i++) {

    int idx = first + i;
    size_t wl = strlen(want[i]);

    if (idx >= nr) return 10 + i;
    if (rs[idx].len != wl || rs[idx].dlen != wl) return 20 + i;
    if (wl && memcmp(rs[idx].data, want[i], wl) != 0) return 30 + i;

  }

  return 0;

}


/* Strip ANSI SGR/CSI and other ESC sequences from a captured tool log and
   drop the one line that announces -F backend activation (it is expected
   only in the fork run).  Returns malloc'd normalized text. */

static char *ct_normalize_log(const char *path) {

  char *raw = NULL;
  size_t rawlen = 0;
  char *out;
  size_t outcap;
  size_t o = 0;
  size_t i;

  if (ct_read_file(path, &raw, &rawlen) != 0) return NULL;

  outcap = rawlen + 1;
  out = malloc(outcap);
  if (!out) { free(raw); return NULL; }

  for (i = 0; i < rawlen; ) {

    unsigned char c = (unsigned char)raw[i];

    if (c == 0x1b && i + 1 < rawlen) {

      unsigned char nxt = (unsigned char)raw[i + 1];

      if (nxt == '[') {

        /* CSI: ESC [ parameter-bytes intermediate-bytes final-byte */
        size_t j = i + 2;

        while (j < rawlen) {

          unsigned char x = (unsigned char)raw[j];

          if (x >= 0x40 && x <= 0x7e) { j++; break; }
          j++;

        }

        i = j;
        continue;

      }

      if (nxt == ')' || nxt == '(' || nxt == '*' || nxt == '+') {

        i += 3; /* ESC ) B / ESC ( B style two-byte sequences */
        continue;

      }

      i += 2;
      continue;

    }

    out[o++] = raw[i++];

  }

  out[o] = 0;
  free(raw);

  /* Drop the -F announcement line.  Work on a copy of lines. */

  char *filtered = malloc(o + 1);
  if (!filtered) { free(out); return NULL; }

  size_t f = 0;
  char *save = NULL;
  char *line;
  char *tmp = strdup(out);

  filtered[0] = 0;

  for (line = strtok_r(tmp, "\n", &save); line;
       line = strtok_r(NULL, "\n", &save)) {

    if (strstr(line, "Forkserver backend active")) continue;

    size_t ll = strlen(line);
    memcpy(filtered + f, line, ll);
    f += ll;
    filtered[f++] = '\n';

  }

  filtered[f] = 0;
  free(tmp);
  free(out);
  return filtered;

}


/* ------------------------------------------------------------------ */
/* Case 1: stdin replay                                                */
/* ------------------------------------------------------------------ */

int test_stdin_replay(const char *tmin, const char *analyze,
                      const char *target) {

  char logp[PATH_MAX], inp[PATH_MAX], seed[PATH_MAX], tlog[PATH_MAX];
  char toolreads[PATH_MAX], minout[PATH_MAX], alog[PATH_MAX];
  char *av0[2];
  afl_runner *r;
  static ct_read rs[CT_MAX_READS];
  int nr = 0, rc;
  ct_proc pr;
  const char *seq[] = {
    "Apadding-0001", "Ap", "Ap", "", "B-tail-check-XX", "short"
  };
  int i;

  CT_CHECK(ct_init() == 0);
  CT_CHECK(ct_shm() == 0);

  ct_path(logp, sizeof(logp), "stdin-runner.log");
  ct_path(inp,  sizeof(inp),  "stdin-input.bin");
  unlink(logp);
  unlink(inp);

  setenv("FST_LOG", logp, 1);
  setenv("FST_MODE", "replay", 1);
  unsetenv("FST_PROTO");
  unsetenv("__AFL_DEFER_FORKSRV");
  unsetenv("__AFL_PERSISTENT");

  av0[0] = (char *)target;
  av0[1] = NULL;

  r = ct_start(target, av0, inp, 1000);
  CT_CHECK_MSG(r != NULL, "stdin runner start: %s", afl_runner_error(NULL));

  for (i = 0; i < 6; i++) {

    afl_run_outcome oc;
    u32 slen = (u32)strlen(seq[i]);

    memset(g_trace, 0, MAP_SIZE);

    rc = afl_runner_run(r, (const u8 *)seq[i], slen, &oc);

    CT_CHECK_MSG(rc == AFL_RUN_OK,
                 "stdin seq[%d] run rc=%d err=%s", i, rc,
                 afl_runner_error(r));
    CT_CHECK_MSG(oc.target_pid > 0, "stdin seq[%d] bad pid", i);
    CT_CHECK_MSG(!oc.stopped, "one-shot target must not report stop");
    CT_CHECK_MSG(WIFEXITED(oc.wait_status) &&
                 WEXITSTATUS(oc.wait_status) == 0,
                 "stdin seq[%d] status=0x%x", i, oc.wait_status);

  }

  pid_t server_pid = afl_runner_server_pid(r);
  afl_runner_close(r);
  CT_CHECK_MSG(kill(server_pid, 0) < 0 && errno == ESRCH,
              "server %d still alive after close", (int)server_pid);

  CT_CHECK(ct_parse_reads(logp, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 6, "expected >=6 reads, got %d", nr);

  rc = ct_check_seq(rs, nr, 0, seq, 6);
  CT_CHECK_MSG(rc == 0, "stdin replay sequence mismatch code=%d "
                        "(nr=%d, r3len=%zu)", rc, nr, rs[3].len);

  CT_CHECK_MSG(rs[3].len == 0 && rs[3].dlen == 0,
               "empty candidate must read zero bytes/EOF, got len=%zu",
               rs[3].len);
  CT_CHECK_MSG(rs[0].is_file == 0 && rs[1].is_file == 0,
               "stdin deliveries must be recorded as src=stdin");

  int ipids[64];
  int ni = ct_parse_init_pids(logp, ipids, 64);
  CT_CHECK_MSG(ni == 6, "normal fork mode: 6 candidate processes, got %d "
                        "INIT records", ni);

  /* Deferred forkserver: the target skips the constructor init and calls
     __afl_manual_init() after a short delay; the handshake must wait. */

  {
    char dlog[PATH_MAX], din[PATH_MAX];
    const char *dseq[] = { "defer-one", "defer-two" };
    afl_runner *r2;

    ct_path(dlog, sizeof(dlog), "defer.log");
    ct_path(din,  sizeof(din),  "defer-in.bin");
    unlink(dlog);
    unlink(din);

    setenv("FST_LOG", dlog, 1);
    setenv("FST_MODE", "defer", 1);
    setenv("__AFL_DEFER_FORKSRV", "1", 1);
    setenv("FST_DEFER_DELAY_MS", "50", 1);

    r2 = ct_start(target, av0, din, 1000);
    CT_CHECK_MSG(r2 != NULL, "deferred runner start: %s",
                 afl_runner_error(NULL));

    for (i = 0; i < 2; i++) {

      afl_run_outcome oc;
      rc = afl_runner_run(r2, (const u8 *)dseq[i],
                          (u32)strlen(dseq[i]), &oc);
      CT_CHECK_MSG(rc == AFL_RUN_OK, "defer run %d: %s", i,
                   afl_runner_error(r2));
      CT_CHECK(WIFEXITED(oc.wait_status) &&
               WEXITSTATUS(oc.wait_status) == 0);

    }

    afl_runner_close(r2);

    CT_CHECK_MSG(ct_log_has(dlog, "defer-pre"),
                 "deferred target did not log pre-init event");

    static ct_read drs[CT_MAX_READS];
    int dnr = 0;
    CT_CHECK(ct_parse_reads(dlog, drs, CT_MAX_READS, &dnr) == 0);
    CT_CHECK_MSG(dnr >= 2, "defer reads=%d", dnr);
    CT_CHECK_MSG(ct_check_seq(drs, dnr, 0, dseq, 2) == 0,
                 "deferred stdin replay mismatch");

    unsetenv("__AFL_DEFER_FORKSRV");
    unsetenv("FST_DEFER_DELAY_MS");
    unsetenv("FST_MODE");
  }

  /* End-to-end: the real afl-tmin -F and afl-analyze -F must replay stdin
     through the one-server backend and drive the target many times. */

  ct_path(seed, sizeof(seed), "seed-stdin.bin");
  ct_path(tlog, sizeof(tlog), "tmin-stdin-tool.log");
  ct_path(toolreads, sizeof(toolreads), "stdin-tool-reads.log");
  ct_path(minout, sizeof(minout), "min-stdin");
  ct_path(alog, sizeof(alog), "analyze-stdin-tool.log");

  CT_CHECK(ct_write_file(seed, "FSTSTDIN-SEED-001", 17) == 0);
  unlink(minout);

  setenv("FST_LOG", toolreads, 1);
  setenv("FST_MODE", "replay", 1);

  {
    char *args[] = {
      (char *)tmin, "-F", "-i", seed, "-o", minout,
      "-m", "none", "-t", "1000", "--", (char *)target, NULL
    };

    CT_CHECK(ct_run_capture(tmin, args, g_work, tlog, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0,
                 "afl-tmin -F stdin failed code=%d sig=%d; see %s",
                 pr.code, pr.sig, tlog);
  }

  CT_CHECK(ct_file_exists(minout));

  CT_CHECK(ct_parse_reads(toolreads, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 5, "tmin -F stdin target reads=%d", nr);
  for (i = 0; i < nr; i++)
    CT_CHECK_MSG(rs[i].is_file == 0, "stdin tool run logged a file read");

  {
    char *aargs[] = {
      (char *)analyze, "-F", "-i", seed,
      "-m", "none", "-t", "1000", "--", (char *)target, NULL
    };

    CT_CHECK(ct_run_capture(analyze, aargs, g_work, alog, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0,
                 "afl-analyze -F stdin failed code=%d sig=%d; see %s",
                 pr.code, pr.sig, alog);
  }

  CT_CHECK(ct_parse_reads(toolreads, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 1 + 4 * 17,
               "analyze -F stdin should do ~69 runs, got %d", nr);

  unsetenv("FST_LOG");
  return 0;

}


/* ------------------------------------------------------------------ */
/* Case 2: file replay (-f / @@ / literal path)                        */
/* ------------------------------------------------------------------ */

int test_file_replay(const char *tmin, const char *analyze,
                     const char *target) {

  char logp[PATH_MAX], cand[PATH_MAX];
  char seed[PATH_MAX], tlog[PATH_MAX], rdlog[PATH_MAX];
  char fpath[PATH_MAX], out[PATH_MAX], alog[PATH_MAX];
  char fpath2[PATH_MAX], rdlog2[PATH_MAX], alog2[PATH_MAX];
  char barelog[PATH_MAX], barerd[PATH_MAX], bareout[PATH_MAX];
  char *avf[3];
  afl_runner *r;
  static ct_read rs[CT_MAX_READS];
  int nr = 0, rc, i;
  ct_proc pr;

  CT_CHECK(ct_init() == 0);
  CT_CHECK(ct_shm() == 0);

  ct_path(logp, sizeof(logp), "file-runner.log");
  ct_path(cand, sizeof(cand), "file-cand.bin");
  unlink(logp);
  unlink(cand);

  setenv("FST_LOG", logp, 1);
  setenv("FST_MODE", "replay", 1);
  unsetenv("FST_PROTO");
  unsetenv("__AFL_DEFER_FORKSRV");
  unsetenv("__AFL_PERSISTENT");

  avf[0] = (char *)target;
  avf[1] = cand;
  avf[2] = NULL;

  r = ct_start(target, avf, NULL, 1000);
  CT_CHECK_MSG(r != NULL, "file runner start: %s", afl_runner_error(NULL));

  const char *fseq[] = {
    "FILE-DATA-ONE-1234", "xy", "xy", "",
    "after-empty-longer-data", "z"
  };

  for (i = 0; i < 6; i++) {

    afl_run_outcome oc;
    size_t fl = strlen(fseq[i]);

    /* Mimic the tool's per-candidate file rewrite (unlink + create). */
    CT_CHECK(ct_write_file(cand, fseq[i], fl) == 0);

    memset(g_trace, 0, MAP_SIZE);

    rc = afl_runner_run(r, NULL, 0, &oc);
    CT_CHECK_MSG(rc == AFL_RUN_OK, "file seq[%d] rc=%d: %s", i, rc,
                 afl_runner_error(r));
    CT_CHECK_MSG(WIFEXITED(oc.wait_status) &&
                 WEXITSTATUS(oc.wait_status) == 0,
                 "file seq[%d] status=0x%x", i, oc.wait_status);

  }

  afl_runner_close(r);

  CT_CHECK(ct_parse_reads(logp, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 6, "file reads=%d", nr);
  rc = ct_check_seq(rs, nr, 0, fseq, 6);
  CT_CHECK_MSG(rc == 0, "file replay sequence mismatch code=%d", rc);

  for (i = 0; i < 6; i++) {

    CT_CHECK_MSG(rs[i].is_file, "read %d must be src=file", i);
    CT_CHECK_MSG(strstr(rs[i].path, "file-cand.bin") != NULL,
                 "read %d path='%s'", i, rs[i].path);

  }

  /* End-to-end -f + @@ with afl-tmin -F. */

  ct_path(seed, sizeof(seed), "seed-file.bin");
  ct_path(fpath, sizeof(fpath), "tool-f-cand.bin");
  ct_path(tlog, sizeof(tlog), "tmin-f-at.log");
  ct_path(rdlog, sizeof(rdlog), "file-tool-at-reads.log");
  ct_path(out, sizeof(out), "min-f-at");

  CT_CHECK(ct_write_file(seed, "FSTFILE-SEED-0001", 16) == 0);
  unlink(out);
  unlink(fpath);

  setenv("FST_LOG", rdlog, 1);

  {
    char *args[] = {
      (char *)tmin, "-F", "-i", seed, "-o", out,
      "-m", "none", "-t", "1000", "-f", fpath,
      "--", (char *)target, "@@", NULL
    };

    CT_CHECK(ct_run_capture(tmin, args, g_work, tlog, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0,
                 "tmin -F -f @@ failed code=%d sig=%d; see %s",
                 pr.code, pr.sig, tlog);
  }

  CT_CHECK(ct_file_exists(out));
  CT_CHECK(ct_parse_reads(rdlog, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 5, "tmin -f @@ reads=%d", nr);
  for (i = 0; i < nr; i++) {

    CT_CHECK_MSG(rs[i].is_file, "-f @@ read %d not file: %s", i,
                 rs[i].path);
    CT_CHECK_MSG(strstr(rs[i].path, "tool-f-cand.bin") != NULL,
                 "-f @@ path '%s'", rs[i].path);
    CT_CHECK_MSG(rs[i].dlen == rs[i].len, "hex/length mismatch");

  }

  /* End-to-end -f with a literal path argument through afl-analyze -F. */

  ct_path(fpath2, sizeof(fpath2), "tool-f-lit.bin");
  ct_path(alog, sizeof(alog), "analyze-f-lit.log");
  ct_path(rdlog2, sizeof(rdlog2), "file-tool-lit-reads.log");

  unlink(fpath2);
  setenv("FST_LOG", rdlog2, 1);

  {
    char *aargs[] = {
      (char *)analyze, "-F", "-i", seed,
      "-m", "none", "-t", "1000", "-f", fpath2,
      "--", (char *)target, fpath2, NULL
    };

    CT_CHECK(ct_run_capture(analyze, aargs, g_work, alog, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0,
                 "analyze -F -f literal failed code=%d sig=%d; see %s",
                 pr.code, pr.sig, alog);
  }

  CT_CHECK(ct_parse_reads(rdlog2, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 1 + 4 * 16, "analyze -f literal reads=%d", nr);
  for (i = 0; i < nr; i++)
    CT_CHECK_MSG(rs[i].is_file && strstr(rs[i].path, "tool-f-lit.bin"),
                 "literal file read %d path='%s'", i, rs[i].path);

  /* Bare @@ with no -f: the tool's auto temp file in cwd is substituted. */

  ct_path(barelog, sizeof(barelog), "tmin-bare-at.log");
  ct_path(barerd, sizeof(barerd), "file-tool-bareat-reads.log");
  ct_path(bareout, sizeof(bareout), "min-bare-at");

  unlink(bareout);
  setenv("FST_LOG", barerd, 1);

  {
    char *args[] = {
      (char *)tmin, "-F", "-i", seed, "-o", bareout,
      "-m", "none", "-t", "1000", "--", (char *)target, "@@", NULL
    };

    CT_CHECK(ct_run_capture(tmin, args, g_work, barelog, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0,
                 "tmin -F bare @@ failed code=%d sig=%d; see %s",
                 pr.code, pr.sig, barelog);
  }

  CT_CHECK(ct_file_exists(bareout));
  CT_CHECK(ct_parse_reads(barerd, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 5, "bare @@ reads=%d", nr);
  for (i = 0; i < nr; i++) {

    CT_CHECK_MSG(rs[i].is_file, "bare @@ read %d not file", i);
    CT_CHECK_MSG(strstr(rs[i].path, ".afl-tmin-temp-") != NULL,
                 "bare @@ path '%s'", rs[i].path);

  }

  unsetenv("FST_LOG");
  return 0;

}


/* ------------------------------------------------------------------ */
/* Case 3: persistent reuse + timeout recovery                         */
/* ------------------------------------------------------------------ */

int test_persistent_recovery(const char *tmin, const char *analyze,
                             const char *target) {

  char logp[PATH_MAX], inp[PATH_MAX], seed[PATH_MAX];
  char toollog[PATH_MAX], toolreads[PATH_MAX], minout[PATH_MAX];
  char atlog[PATH_MAX], atreads[PATH_MAX];
  char *av0[2];
  afl_runner *r;
  static ct_read rs[CT_MAX_READS];
  int nr = 0, rc, i;
  ct_proc pr;

  CT_CHECK(ct_init() == 0);
  CT_CHECK(ct_shm() == 0);

  ct_path(logp, sizeof(logp), "persist-runner.log");
  ct_path(inp, sizeof(inp), "persist-in.bin");
  unlink(logp);
  unlink(inp);

  setenv("FST_LOG", logp, 1);
  setenv("FST_MODE", "persist", 1);
  setenv("__AFL_PERSISTENT", "1", 1);
  unsetenv("__AFL_DEFER_FORKSRV");
  unsetenv("FST_PROTO");

  av0[0] = (char *)target;
  av0[1] = NULL;

  /* Tight per-round deadline: the HANG candidate sleeps 5s. */
  r = ct_start(target, av0, inp, 300);
  CT_CHECK_MSG(r != NULL, "persistent runner start: %s",
               afl_runner_error(NULL));

  const char *rounds[] = {
    "persist-round-1", "persist-round-2", "HANG",
    "recovery-payload-OK", "after-recovery-2"
  };
  int hang_idx = 2;

  for (i = 0; i < 5; i++) {

    afl_run_outcome oc;
    memset(g_trace, 0, MAP_SIZE);

    rc = afl_runner_run(r, (const u8 *)rounds[i],
                        (u32)strlen(rounds[i]), &oc);

    CT_CHECK_MSG(rc == AFL_RUN_OK, "persist round %d rc=%d: %s", i, rc,
                 afl_runner_error(r));

    if (i == hang_idx) {

      CT_CHECK_MSG(oc.timed_out, "HANG round must be reported timed out");

    } else {

      CT_CHECK_MSG(!oc.timed_out, "round %d must not time out", i);
      CT_CHECK_MSG(oc.stopped,
                   "round %d must end at the loop boundary (stopped)", i);
      CT_CHECK_MSG(WIFSTOPPED(oc.wait_status),
                   "round %d status=0x%x not WIFSTOPPED", i,
                   oc.wait_status);

    }

  }

  pid_t server_pid = afl_runner_server_pid(r);
  afl_runner_close(r);
  CT_CHECK_MSG(kill(server_pid, 0) < 0 && errno == ESRCH,
               "persistent server %d survived close", (int)server_pid);

  unsetenv("__AFL_PERSISTENT");

  int ipids[16];
  int ni = ct_parse_init_pids(logp, ipids, 16);
  CT_CHECK_MSG(ni == 2,
               "expected one persistent process + one replacement after "
               "timeout, got %d INIT pids", ni);
  CT_CHECK_MSG(ipids[0] != ipids[1],
               "recovery must use a fresh process identity");

  CT_CHECK(ct_parse_reads(logp, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 5, "persist reads=%d", nr);
  CT_CHECK_MSG(ct_check_seq(rs, nr, 0, rounds, 5) == 0,
               "persistent replay/recovery payload mismatch");

  /* First three rounds (incl. HANG) ran in process P1; the recovered rounds
     ran in the fresh P2. */
  for (i = 0; i <= hang_idx; i++)
    CT_CHECK_MSG(rs[i].pid == ipids[0],
                 "round %d pid=%d expected original %d", i, rs[i].pid,
                 ipids[0]);
  for (i = hang_idx + 1; i < 5; i++)
    CT_CHECK_MSG(rs[i].pid == ipids[1],
                 "recovery round %d pid=%d expected replacement %d",
                 i, rs[i].pid, ipids[1]);

  /* Tool-driven persistent run with afl-analyze -F: every one of the 41
     rounds must be served by the SAME persistent process. */

  ct_path(seed, sizeof(seed), "persist-seed.bin");
  ct_path(atlog, sizeof(atlog), "analyze-persist.log");
  ct_path(atreads, sizeof(atreads), "persist-tool-analyze-reads.log");

  CT_CHECK(ct_write_file(seed, "xxxxxxxxxx", 10) == 0);

  setenv("__AFL_PERSISTENT", "1", 1);
  setenv("FST_MODE", "persist", 1);
  setenv("FST_LOG", atreads, 1);

  {
    char *aargs[] = {
      (char *)analyze, "-F", "-i", seed,
      "-m", "none", "-t", "2000", "--", (char *)target, NULL
    };

    CT_CHECK(ct_run_capture(analyze, aargs, g_work, atlog, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0,
                 "analyze -F persistent failed code=%d sig=%d; see %s",
                 pr.code, pr.sig, atlog);
  }

  int tipids[16];
  int tni = ct_parse_init_pids(atreads, tipids, 16);
  CT_CHECK_MSG(tni == 1,
               "tool persistent analyze must start exactly one target "
               "process, got %d INIT", tni);

  CT_CHECK(ct_parse_reads(atreads, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 41, "tool persistent analyze reads=%d", nr);
  for (i = 0; i < nr; i++)
    CT_CHECK_MSG(rs[i].pid == tipids[0],
                 "persistent tool round %d changed pid to %d (want %d)",
                 i, rs[i].pid, tipids[0]);

  /* Same guarantee for afl-tmin -F in persistent mode. */

  ct_path(toollog, sizeof(toollog), "tmin-persist.log");
  ct_path(toolreads, sizeof(toolreads), "persist-tool-tmin-reads.log");
  ct_path(minout, sizeof(minout), "min-persist");

  unlink(minout);
  setenv("FST_LOG", toolreads, 1);

  {
    char *targs[] = {
      (char *)tmin, "-F", "-i", seed, "-o", minout,
      "-m", "none", "-t", "2000", "--", (char *)target, NULL
    };

    CT_CHECK(ct_run_capture(tmin, targs, g_work, toollog, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0,
                 "tmin -F persistent failed code=%d sig=%d; see %s",
                 pr.code, pr.sig, toollog);
  }

  CT_CHECK(ct_file_exists(minout));

  int tnpids[16];
  int tnn = ct_parse_init_pids(toolreads, tnpids, 16);
  CT_CHECK_MSG(tnn == 1,
               "tool persistent tmin must start exactly one target process, "
               "got %d INIT", tnn);

  CT_CHECK(ct_parse_reads(toolreads, rs, CT_MAX_READS, &nr) == 0);
  CT_CHECK_MSG(nr >= 5, "tool persistent tmin reads=%d", nr);
  for (i = 0; i < nr; i++)
    CT_CHECK_MSG(rs[i].pid == tnpids[0],
                 "persistent tmin round %d changed pid", i);

  unsetenv("__AFL_PERSISTENT");
  unsetenv("FST_LOG");
  return 0;

}


/* ------------------------------------------------------------------ */
/* Case 4: tool feedback parity (tmin variants + analyze + -F/-Q)    */
/* ------------------------------------------------------------------ */

static int run_tmin_pair(const char *tmin, const char *target,
                         const char *seed, const char *out_direct,
                         const char *out_fork, char **extra, int nextra,
                         const char *fst_mode, const char *extra_env,
                         ct_proc *pd, ct_proc *pf, char *logd, size_t ld_n,
                         char *logf, size_t lf_n) {

  char logd_path[PATH_MAX], logf_path[PATH_MAX];
  char *argsd[64], *argsf[64];
  int ad = 0, af = 0, i;

  (void)ld_n; (void)lf_n;
  ct_path(logd_path, sizeof(logd_path), logd);
  ct_path(logf_path, sizeof(logf_path), logf);

  if (fst_mode) setenv("FST_MODE", fst_mode, 1);
  else unsetenv("FST_MODE");

  if (extra_env) setenv(extra_env, "1", 1);
  else unsetenv("AFL_TMIN_EXACT");

  unsetenv("FST_LOG");
  unsetenv("__AFL_PERSISTENT");
  unsetenv("__AFL_DEFER_FORKSRV");
  unsetenv("FST_PROTO");

  argsd[ad++] = (char *)tmin;
  argsd[ad++] = "-i"; argsd[ad++] = (char *)seed;
  argsd[ad++] = "-o"; argsd[ad++] = (char *)out_direct;
  argsd[ad++] = "-m"; argsd[ad++] = "none";
  argsd[ad++] = "-t"; argsd[ad++] = "1000";
  for (i = 0; i < nextra; i++) argsd[ad++] = extra[i];
  argsd[ad++] = "--"; argsd[ad++] = (char *)target;
  argsd[ad] = NULL;

  argsf[af++] = (char *)tmin;
  argsf[af++] = "-F";
  argsf[af++] = "-i"; argsf[af++] = (char *)seed;
  argsf[af++] = "-o"; argsf[af++] = (char *)out_fork;
  argsf[af++] = "-m"; argsf[af++] = "none";
  argsf[af++] = "-t"; argsf[af++] = "1000";
  for (i = 0; i < nextra; i++) argsf[af++] = extra[i];
  argsf[af++] = "--"; argsf[af++] = (char *)target;
  argsf[af] = NULL;

  if (ct_run_capture(tmin, argsd, g_work, logd_path, pd) != 0) return -1;
  if (ct_run_capture(tmin, argsf, g_work, logf_path, pf) != 0) return -1;

  if (extra_env && !strcmp(extra_env, "AFL_TMIN_EXACT"))
    unsetenv("AFL_TMIN_EXACT");

  return 0;

}


int test_feedback_modes(const char *tmin, const char *analyze,
                       const char *target) {

  char seed[PATH_MAX], mask[PATH_MAX];
  char od1[PATH_MAX], of1[PATH_MAX];
  char od2[PATH_MAX], of2[PATH_MAX];
  char od3[PATH_MAX], of3[PATH_MAX];
  char od4[PATH_MAX], of4[PATH_MAX];
  char od5[PATH_MAX], of5[PATH_MAX];
  char od6[PATH_MAX], of6[PATH_MAX];
  char alog_d[PATH_MAX], alog_f[PATH_MAX];
  char cq_tlog[PATH_MAX], cq_alog[PATH_MAX];
  ct_proc pd, pf, pr;
  int eq, i;

  CT_CHECK(ct_init() == 0);
  CT_CHECK(ct_shm() == 0);

  ct_path(seed, sizeof(seed), "feedback-seed.bin");
  ct_path(mask, sizeof(mask), "feedback-mask.bin");

  CT_CHECK(ct_write_file(seed, "FDBK-0123456", 12) == 0);

  /* A selective mask: ignore the unconditional edge and the whole
     first-byte-derived edge region, while leaving the length and last-byte
     edges (and the runtime's own marker) live so the tool still detects
     instrumentation.  This exercises -B's mask application without wiping
     the bitmap entirely. */
  {
    static unsigned char m[MAP_SIZE];
    int i;
    memset(m, 0, sizeof(m));
    m[17] = 0xff;
    for (i = 64; i <= 127; i++) m[i] = 0xff;
    CT_CHECK(ct_write_file(mask, m, MAP_SIZE) == 0);
  }

  /* 1. Ordinary instrumented minimization. */
  ct_path(od1, sizeof(od1), "fb-normal.direct");
  ct_path(of1, sizeof(of1), "fb-normal.fork");
  unlink(od1); unlink(of1);
  CT_CHECK(run_tmin_pair(tmin, target, seed, od1, of1, NULL, 0,
                         "replay", NULL, &pd, &pf,
                         "fb-normal.d.log", 0,
                         "fb-normal.f.log", 0) == 0);
  CT_CHECK_MSG(pd.exited && pd.code == 0, "direct normal tmin rc=%d", pd.code);
  CT_CHECK_MSG(pf.exited && pf.code == 0, "fork normal tmin rc=%d", pf.code);
  eq = ct_files_equal(od1, of1);
  CT_CHECK_MSG(eq == 1, "normal tmin direct vs -F bytes differ (eq=%d)", eq);

  /* 2. -e edge-only classification. */
  ct_path(od2, sizeof(od2), "fb-e.direct");
  ct_path(of2, sizeof(of2), "fb-e.fork");
  unlink(od2); unlink(of2);
  {
    char *ex[] = { "-e" };
    CT_CHECK(run_tmin_pair(tmin, target, seed, od2, of2, ex, 1,
                           "replay", NULL, &pd, &pf,
                           "fb-e.d.log", 0, "fb-e.f.log", 0) == 0);
  }
  CT_CHECK_MSG(pd.code == 0 && pf.code == 0, "-e runs failed");
  eq = ct_files_equal(od2, of2);
  CT_CHECK_MSG(eq == 1, "-e tmin direct vs -F bytes differ (eq=%d)", eq);

  /* 3. -B bitmap mask. */
  ct_path(od3, sizeof(od3), "fb-b.direct");
  ct_path(of3, sizeof(of3), "fb-b.fork");
  unlink(od3); unlink(of3);
  {
    char *ex[] = { "-B", mask };
    CT_CHECK(run_tmin_pair(tmin, target, seed, od3, of3, ex, 2,
                           "replay", NULL, &pd, &pf,
                           "fb-b.d.log", 0, "fb-b.f.log", 0) == 0);
  }
  CT_CHECK_MSG(pd.code == 0 && pf.code == 0, "-B runs failed");
  eq = ct_files_equal(od3, of3);
  CT_CHECK_MSG(eq == 1, "-B tmin direct vs -F bytes differ (eq=%d)", eq);
  /* The mask must actually change the minimization versus the unmasked run
     (the first-byte edges it hides drive the leading 'F' decision). */
  eq = ct_files_equal(of1, of3);
  CT_CHECK_MSG(eq == 0, "-B mask had no effect on the -F result (eq=%d)", eq);

  /* 4. -x: non-zero exit is a crash.  The exitnz target exits 3 on every
     candidate, so both modes accept every reduction down to zero bytes. */
  ct_path(od4, sizeof(od4), "fb-x.direct");
  ct_path(of4, sizeof(of4), "fb-x.fork");
  unlink(od4); unlink(of4);
  {
    char *ex[] = { "-x" };
    CT_CHECK(run_tmin_pair(tmin, target, seed, od4, of4, ex, 1,
                           "exitnz", NULL, &pd, &pf,
                           "fb-x.d.log", 0, "fb-x.f.log", 0) == 0);
  }
  CT_CHECK_MSG(pd.code == 0 && pf.code == 0, "-x runs failed");
  eq = ct_files_equal(od4, of4);
  CT_CHECK_MSG(eq == 1, "-x tmin direct vs -F bytes differ (eq=%d)", eq);
  {
    struct stat st;
    CT_CHECK_MSG(stat(of4, &st) == 0 && st.st_size == 0,
                 "-x crash-everything should shrink to empty, size=%lld",
                 (long long)st.st_size);
  }

  /* 5. Crash target without AFL_TMIN_EXACT: every crashing candidate kept,
     again shrinking to empty in both modes. */
  ct_path(od5, sizeof(od5), "fb-crash.direct");
  ct_path(of5, sizeof(of5), "fb-crash.fork");
  unlink(od5); unlink(of5);
  CT_CHECK(run_tmin_pair(tmin, target, seed, od5, of5, NULL, 0,
                         "crash", NULL, &pd, &pf,
                         "fb-crash.d.log", 0, "fb-crash.f.log", 0) == 0);
  CT_CHECK_MSG(pd.code == 0 && pf.code == 0, "crash runs failed");
  eq = ct_files_equal(od5, of5);
  CT_CHECK_MSG(eq == 1, "crash tmin direct vs -F bytes differ (eq=%d)", eq);
  {
    struct stat st;
    CT_CHECK_MSG(stat(of5, &st) == 0 && st.st_size == 0,
                 "crash mode should shrink to empty, size=%lld",
                 (long long)st.st_size);
  }

  /* 6. Crash target with AFL_TMIN_EXACT: only path-matching crashes kept;
     the decision must be identical across execution backends. */
  ct_path(od6, sizeof(od6), "fb-exact.direct");
  ct_path(of6, sizeof(of6), "fb-exact.fork");
  unlink(od6); unlink(of6);
  CT_CHECK(run_tmin_pair(tmin, target, seed, od6, of6, NULL, 0,
                         "crash", "AFL_TMIN_EXACT", &pd, &pf,
                         "fb-exact.d.log", 0, "fb-exact.f.log", 0) == 0);
  CT_CHECK_MSG(pd.code == 0 && pf.code == 0,
               "AFL_TMIN_EXACT runs failed d=%d f=%d", pd.code, pf.code);
  eq = ct_files_equal(od6, of6);
  CT_CHECK_MSG(eq == 1,
               "AFL_TMIN_EXACT tmin direct vs -F bytes differ (eq=%d)", eq);
  {
    struct stat st;
    if (stat(of6, &st) == 0)
      CT_CHECK_MSG(st.st_size > 0,
                   "exact crash minimization should retain bytes");
  }

  /* Analyze: full byte-classification report must be textually identical
     between direct and -F once ANSI color and the -F announcement are
     normalized away.  Abnormal target exits are folded into the checksum
     exactly as in direct mode (covered here by the replay target exit 0;
     the crash/exitnz parity above covers status handling). */

  ct_path(alog_d, sizeof(alog_d), "fb-analyze.d.log");
  ct_path(alog_f, sizeof(alog_f), "fb-analyze.f.log");

  setenv("FST_MODE", "replay", 1);
  unsetenv("FST_LOG");

  {
    char *ad[] = {
      (char *)analyze, "-i", seed, "-m", "none", "-t", "1000",
      "--", (char *)target, NULL
    };
    char *af[] = {
      (char *)analyze, "-F", "-i", seed, "-m", "none", "-t", "1000",
      "--", (char *)target, NULL
    };
    CT_CHECK(ct_run_capture(analyze, ad, g_work, alog_d, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0, "direct analyze rc=%d", pr.code);
    CT_CHECK(ct_run_capture(analyze, af, g_work, alog_f, &pr) == 0);
    CT_CHECK_MSG(pr.exited && pr.code == 0, "fork analyze rc=%d", pr.code);
  }

  char *nd = ct_normalize_log(alog_d);
  char *nf = ct_normalize_log(alog_f);
  CT_CHECK_MSG(nd && nf, "normalize analyze logs");
  CT_CHECK_MSG(strstr(nd, "Analysis complete.") != NULL,
               "direct analyze report missing completion");
  CT_CHECK_MSG(strstr(nf, "Analysis complete.") != NULL,
               "fork analyze report missing completion");
  CT_CHECK_MSG(strcmp(nd, nf) == 0,
               "analyze reports differ between direct and -F\n--- direct "
               "normalized ---\n%s\n--- fork normalized ---\n%s", nd, nf);
  free(nd);
  free(nf);

  /* -F and -Q together must be an explicit fatal error in both tools. */

  ct_path(cq_tlog, sizeof(cq_tlog), "cq-tmin.log");
  ct_path(cq_alog, sizeof(cq_alog), "cq-analyze.log");

  {
    char *args[] = {
      (char *)tmin, "-F", "-Q", "-i", seed, "-o", od1,
      "-m", "none", "-t", "1000", "--", (char *)target, NULL
    };
    CT_CHECK(ct_run_capture(tmin, args, g_work, cq_tlog, &pr) == 0);
    CT_CHECK_MSG(!(pr.exited && pr.code == 0),
                  "tmin -F -Q must fail, got code=%d", pr.code);
    CT_CHECK_MSG(ct_log_has(cq_tlog, "mutually exclusive"),
                 "tmin -F -Q error message missing");
  }

  {
    char *args[] = {
      (char *)analyze, "-F", "-Q", "-i", seed,
      "-m", "none", "-t", "1000", "--", (char *)target, NULL
    };
    CT_CHECK(ct_run_capture(analyze, args, g_work, cq_alog, &pr) == 0);
    CT_CHECK_MSG(!(pr.exited && pr.code == 0),
                  "analyze -F -Q must fail, got code=%d", pr.code);
    CT_CHECK_MSG(ct_log_has(cq_alog, "mutually exclusive"),
                 "analyze -F -Q error message missing");
  }

  return 0;

}


/* ------------------------------------------------------------------ */
/* Case 5: protocol errors                                             */
/* ------------------------------------------------------------------ */

int test_protocol_errors(const char *tmin, const char *analyze,
                         const char *target) {

  char seed[PATH_MAX], out[PATH_MAX], tlog[PATH_MAX], alog[PATH_MAX];
  char *av0[2];
  ct_proc pr;

  CT_CHECK(ct_init() == 0);
  CT_CHECK(ct_shm() == 0);

  av0[0] = (char *)target;
  av0[1] = NULL;

  struct {

    const char *script;
    int         start_fails;   /* afl_runner_start returns NULL */
    const char *want;          /* substring of the error message */

  } cases[] = {

    { "hello-eof",      1, "handshake" },
    { "hello-short",    1, "handshake" },
    { "pid-zero",       0, "invalid PID" },
    { "pid-short",      0, "PID frame" },
    { "status-short",   0, "status frame" },
    { "status-eof",     0, "status frame" },

  };

  for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {

    afl_runner *r;

    setenv("FST_PROTO", cases[c].script, 1);
    setenv("__AFL_DEFER_FORKSRV", "1", 1);
    unsetenv("FST_MODE");
    unsetenv("FST_LOG");

    r = ct_start(target, av0, NULL, 300);

    if (cases[c].start_fails) {

      CT_CHECK_MSG(r == NULL, "%s: start should fail", cases[c].script);
      CT_CHECK_MSG(strstr(afl_runner_error(NULL), cases[c].want) != NULL,
                   "%s: error '%s' does not contain '%s'",
                   cases[c].script, afl_runner_error(NULL), cases[c].want);

    } else {

      CT_CHECK_MSG(r != NULL, "%s: start should succeed: %s",
                   cases[c].script, afl_runner_error(NULL));

      afl_run_outcome oc;
      afl_run_rc rc = afl_runner_run(r, NULL, 0, &oc);

      CT_CHECK_MSG(rc != AFL_RUN_OK,
                   "%s: run must fail, got rc=%d", cases[c].script, rc);
      CT_CHECK_MSG(rc == AFL_RUN_PROTOCOL,
                   "%s: expected AFL_RUN_PROTOCOL, got %d",
                   cases[c].script, rc);
      CT_CHECK_MSG(strstr(afl_runner_error(r), cases[c].want) != NULL,
                   "%s: error '%s' does not contain '%s'",
                   cases[c].script, afl_runner_error(r), cases[c].want);

      afl_runner_close(r);

    }

  }

  unsetenv("FST_PROTO");
  unsetenv("__AFL_DEFER_FORKSRV");

  /* Tool-level: a short status frame must make afl-tmin -F abort loudly,
     never exit as a normal target run and never fall back to direct mode. */

  ct_path(seed, sizeof(seed), "proto-seed.bin");
  ct_path(out, sizeof(out), "proto-min-out");
  ct_path(tlog, sizeof(tlog), "proto-tool-tmin.log");
  ct_path(alog, sizeof(alog), "proto-tool-analyze.log");

  CT_CHECK(ct_write_file(seed, "PROTO-SEED-DATA", 15) == 0);
  unlink(out);

  setenv("FST_PROTO", "status-short", 1);
  setenv("__AFL_DEFER_FORKSRV", "1", 1);

  {
    char *args[] = {
      (char *)tmin, "-F", "-i", seed, "-o", out,
      "-m", "none", "-t", "300", "--", (char *)target, NULL
    };

    CT_CHECK(ct_run_capture(tmin, args, g_work, tlog, &pr) == 0);
    CT_CHECK_MSG(!(pr.exited && pr.code == 0),
                 "tmin -F against broken peer must fail, code=%d sig=%d",
                 pr.code, pr.sig);
    CT_CHECK_MSG(ct_log_has(tlog, "Forkserver"),
                 "tmin log must mention the forkserver failure:\n");
    CT_CHECK_MSG(ct_log_has(tlog, "status frame"),
                 "tmin log must report the incomplete status frame");
    CT_CHECK_MSG(!ct_file_exists(out),
                 "tmin must not write an output after a protocol failure");
  }

  /* Handshake interruption through afl-analyze -F. */

  setenv("FST_PROTO", "hello-eof", 1);

  {
    char *args[] = {
      (char *)analyze, "-F", "-i", seed,
      "-m", "none", "-t", "300", "--", (char *)target, NULL
    };

    CT_CHECK(ct_run_capture(analyze, args, g_work, alog, &pr) == 0);
    CT_CHECK_MSG(!(pr.exited && pr.code == 0),
                 "analyze -F against handshake-dead peer must fail");
    CT_CHECK_MSG(ct_log_has(alog, "Unable to start forkserver"),
                 "analyze log must report forkserver start failure");
    CT_CHECK_MSG(ct_log_has(alog, "handshake"),
                 "analyze log must mention handshake failure");
  }

  unsetenv("FST_PROTO");
  unsetenv("__AFL_DEFER_FORKSRV");

  return 0;

}
