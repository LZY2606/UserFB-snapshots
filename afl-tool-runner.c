/*
  Copyright 2026 Google LLC All rights reserved.

  Licensed under the Apache License, Version 2.0 (the "License");
  you may not use this file except in compliance with the License.
  You may obtain a copy of the License at:

    http://www.apache.org/licenses/LICENSE-2.0

  Unless required by applicable law or agreed to in writing, software
  distributed under the License is distributed on an "AS IS" BASIS,
  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
  See the License for the specific language governing permissions and
  limitations under the License.
*/

/*
   Shared forkserver execution backend for afl-tmin and afl-analyze.

   Protocol summary (identical to afl-fuzz's init_forkserver/run_target and
   llvm_mode/afl-llvm-rt.o.c):

     tool                                target (forkserver, fd 198/199)
       |  pipe(st): server -> tool         |
       |  pipe(ctl): tool -> server       |
       |                                    | execv(target), runtime ctor
       |  <------- 4-byte hello --------- |  (four zero bytes)
       |                                    |
       |  ------- 4-byte cmd (u32) ------> |  previous run timed out?
       |  <------- 4-byte child PID ------- |  fork()/SIGCONT candidate
       |  <------- 4-byte wait status ----- |  waitpid()/WUNTRACED relay
       |                                    |
       ... repeated per candidate ...

   In persistent mode the candidate stops itself at the __AFL_LOOP()
   boundary (wait status WIFSTOPPED); the next request resumes it with
   SIGCONT instead of forking a new process.  A candidate that outlives its
   deadline is SIGKILLed; the relayed status is consumed and the next
   request carries the "previous run was killed" word so the runtime can
   reap a stopped child caught in the timeout race.
*/

#include "afl-tool-runner.h"

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <time.h>

#include <sys/wait.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/stat.h>

struct afl_runner {

  afl_run_cfg   cfg;            /* Copied configuration                      */

  pid_t         server_pid;     /* PID of the exec'd forkserver              */

  int           ctl_fd;         /* Tool -> server control pipe (write end)   */
  int           st_fd;          /* Server -> tool status pipe (read end)     */
  int           in_fd;          /* Stable stdin candidate file, or -1        */

  u32           prev_killed;    /* Command word for the next request         */
  pid_t         target_pid;     /* Most recent candidate PID                 */

  volatile s32 *active_pid;     /* Tool's child_pid, kept in sync            */

  int           closed;
  char          err[256];

};

/* Most recent start failure, for afl_runner_error(NULL). */

static char g_start_err[256];

/* Singleton used by the atexit() safety net.  Each tool process creates at
   most one runner; contract tests create and close several sequentially. */

static afl_runner *g_atexit_runner;


static void set_err(afl_runner *r, const char *fmt, ...) {

  va_list ap;
  char *buf = r ? r->err : g_start_err;
  /* Do NOT write sizeof(r ? r->err : g_start_err): the conditional's array
     operands decay to pointers and sizeof would yield sizeof(char *) (8),
     truncating every message to seven characters. */
  size_t n  = r ? sizeof(r->err) : sizeof(g_start_err);

  va_start(ap, fmt);
  vsnprintf(buf, n, fmt, ap);
  va_end(ap);

}


const char *afl_runner_error(const afl_runner *r) {

  return r ? r->err : g_start_err;

}


pid_t afl_runner_server_pid(const afl_runner *r) {

  return r ? r->server_pid : -1;

}


/* Exact-size write loop (EINTR retried). */

static int write_full(int fd, const void *buf, size_t len) {

  const char *p = (const char *)buf;

  while (len) {

    ssize_t w = write(fd, p, len);

    if (w < 0) {

      if (errno == EINTR) continue;
      return -1;

    }

    if (w == 0) {

      errno = EPIPE;
      return -1;

    }

    p   += w;
    len -= (size_t)w;

  }

  return 0;

}


/* Exact-size read loop.  Returns 0 on success, -1 on error, EOF or a short
   read (a peer that sent a partial frame and closed is a protocol error). */

static int read_full(int fd, void *buf, size_t len) {

  char *p = (char *)buf;
  size_t got = 0;

  while (got < len) {

    ssize_t r = read(fd, p + got, len - got);

    if (r < 0) {

      if (errno == EINTR) continue;
      return -1;

    }

    if (r == 0) return -1; /* EOF before the full frame */

    got += (size_t)r;

  }

  return 0;

}


/* Poll timeout in milliseconds, clamped to the range poll() accepts. */

static int poll_timeout_ms(u32 ms) {

  if (ms > 2000000000u) ms = 2000000000u;
  return (int)ms;

}


/* Read one 4-byte protocol word, bounded by a poll() deadline.
   Returns 0 and fills *word; 1 if the deadline expired (*timed_out set);
   -1 on a pipe error / incomplete frame / EOF. */

static int read_word_deadline(int fd, u32 *word, u32 timeout_ms,
                              int *timed_out) {

  struct pollfd pfd;
  u32 tmp = 0;
  int pr;

  *timed_out = 0;

  pfd.fd      = fd;
  pfd.events  = POLLIN;
  pfd.revents = 0;

  /* Poll with the budget; EINTR (e.g. a user signal) is retried rather
     than surfacing a spurious protocol error. */

  for (;;) {

    pfd.revents = 0;
    pr = poll(&pfd, 1, poll_timeout_ms(timeout_ms));

    if (pr > 0) break;

    if (pr == 0) {

      *timed_out = 1;
      return 1;

    }

    if (errno == EINTR) continue;
    return -1;

  }

  if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) &&
      !(pfd.revents & POLLIN))
    return -1;

  if (read_full(fd, &tmp, sizeof(tmp)) != 0) return -1;

  *word = tmp;
  return 0;

}


/* Monotonic elapsed time for one candidate round. */

static u32 elapsed_ms(const struct timespec *start) {

  struct timespec now;
  long ms;

  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;

  ms = (now.tv_sec - start->tv_sec) * 1000L +
       (now.tv_nsec - start->tv_nsec) / 1000000L;

  return ms < 0 ? 0 : (u32)ms;

}


static void afl_runner_atexit_trampoline(void);


/* Fork/exec the target as the long-lived forkserver.  Runs in the child.
   ctl_rd/st_wr are the pipe ends that become FORKSRV_FD/+1; in_fd is the
   stable stdin file (or -1 for /dev/null).  This function never returns on
   success; on exec failure the child exits with 127. */

static void spawn_server_child(const afl_run_cfg *cfg, int ctl_rd,
                               int st_wr, int in_fd) {

  struct rlimit r;
  int dn;

  /* Make sure descriptors 198/199 are available, matching afl-fuzz. */

  if (!getrlimit(RLIMIT_NOFILE, &r) && r.rlim_cur < FORKSRV_FD + 2) {

    r.rlim_cur = FORKSRV_FD + 2;
    setrlimit(RLIMIT_NOFILE, &r); /* Ignore errors */

  }

  if (cfg->mem_limit_mb) {

    r.rlim_max = r.rlim_cur = (rlim_t)cfg->mem_limit_mb << 20;

#ifdef RLIMIT_AS

    setrlimit(RLIMIT_AS, &r); /* Ignore errors */

#else

    setrlimit(RLIMIT_DATA, &r); /* Ignore errors */

#endif /* ^RLIMIT_AS */

  }

  /* Dumping cores can stall and complicate SIGKILL recovery. */

  r.rlim_max = r.rlim_cur = 0;
  setrlimit(RLIMIT_CORE, &r); /* Ignore errors */

  /* Own session/process group so cleanup and signal handling are tidy. */

  setsid();

  /* Standard descriptors: stdout/stderr go to /dev/null; stdin is either the
     stable candidate file (default stdin delivery) or /dev/null (file/@@
     delivery). */

  if (in_fd >= 0) {

    if (dup2(in_fd, 0) < 0) _exit(127);
    if (in_fd != 0) close(in_fd);

  } else {

    dn = open("/dev/null", O_RDWR);
    if (dn < 0) _exit(127);
    if (dup2(dn, 0) < 0) _exit(127);
    if (dn != 0) close(dn);

  }

  dn = open("/dev/null", O_RDWR);

  if (dn >= 0) {

    if (dup2(dn, 1) < 0 || dup2(dn, 2) < 0) _exit(127);
    if (dn > 2) close(dn);

  }

  /* Forkserver control/status pipes onto the protocol descriptors. */

  if (dup2(ctl_rd, FORKSRV_FD) < 0)     _exit(127);
  if (dup2(st_wr, FORKSRV_FD + 1) < 0)  _exit(127);

  close(ctl_rd);
  close(st_wr);

  execv(cfg->target_path, cfg->argv);

  /* execv() only returns on failure.  The parent learns about this via the
     missing hello / EOF and reaps this exit status. */

  _exit(127);

}


afl_runner *afl_runner_start(const afl_run_cfg *cfg) {

  int st_pipe[2] = { -1, -1 };
  int ctl_pipe[2] = { -1, -1 };
  int in_fd = -1;
  pid_t pid;
  u32 hello = 0;
  int timed_out = 0;
  u32 hs_ms;
  afl_runner *r;
  int status;

  g_start_err[0] = 0;

  if (!cfg || !cfg->target_path || !cfg->argv || !cfg->argv[0]) {

    set_err(NULL, "invalid runner configuration");
    return NULL;

  }

  if (cfg->timeout_ms < 10) {

    set_err(NULL, "timeout too small (%u ms)", cfg->timeout_ms);
    return NULL;

  }

  /* A write to a pipe whose server end vanished must surface as an error,
     not kill the tool with SIGPIPE. */

  signal(SIGPIPE, SIG_IGN);

  if (pipe(st_pipe) != 0 || pipe(ctl_pipe) != 0) {

    set_err(NULL, "pipe() failed: %s", strerror(errno));
    goto fail_pipes;

  }

  /* Stable stdin candidate file.  Recreate it with a fresh inode so the
     server's inherited descriptor and the runner's rewrite descriptor share
     one open file description (and therefore one offset) for the lifetime
     of this runner. */

  if (cfg->stdin_path) {

    unlink(cfg->stdin_path); /* Ignore errors */

    in_fd = open(cfg->stdin_path, O_RDWR | O_CREAT | O_EXCL, 0600);

    if (in_fd < 0) {

      set_err(NULL, "unable to create input file '%s': %s",
              cfg->stdin_path, strerror(errno));
      goto fail;

    }

  }

  r = calloc(1, sizeof(*r));

  if (!r) {

    set_err(NULL, "out of memory");
    goto fail;

  }

  r->cfg        = *cfg;
  r->ctl_fd     = ctl_pipe[1];   /* Parent keeps the write end of ctl */
  r->st_fd      = st_pipe[0];    /* Parent keeps the read end of st   */
  r->in_fd      = in_fd;
  r->active_pid = cfg->active_pid;
  r->server_pid = -1;
  r->target_pid = -1;

  pid = fork();

  if (pid < 0) {

    set_err(r, "fork() failed: %s", strerror(errno));
    snprintf(g_start_err, sizeof(g_start_err), "%s", r->err);
    free(r);
    goto fail;

  }

  if (pid == 0) {

    /* The child only needs ctl_pipe[0] and st_pipe[1] (handed to
       spawn_server_child); close the ends the parent keeps. */

    close(ctl_pipe[1]);
    close(st_pipe[0]);

    spawn_server_child(cfg, ctl_pipe[0], st_pipe[1], in_fd);

    _exit(127); /* Unreachable unless spawn_server_child returned. */

  }

  /* Parent: keep ctl_pipe[1] (r->ctl_fd) and st_pipe[0] (r->st_fd). */

  r->server_pid = pid;

  close(ctl_pipe[0]);
  close(st_pipe[1]);

  /* Handshake: the runtime writes four bytes once its forkserver loop is
     ready.  Deferred-init targets (__AFL_DEFER_FORKSRV) only do this once
     the target calls __afl_manual_init(), so allow the ten-fold timeout. */

  hs_ms = (u32)((u64)cfg->timeout_ms * FORK_WAIT_MULT);

  if (read_word_deadline(r->st_fd, &hello, hs_ms, &timed_out) != 0 ||
      timed_out) {

    /* Build the message in disjoint buffers first: set_err() formats into
       r->err, so feeding r->err back as a %s argument would overlap. */

    char base[256];
    char extra[192];

    extra[0] = 0;

    if (timed_out)
      snprintf(base, sizeof(base),
               "forkserver handshake timed out after %u ms (target did "
               "not initialize the forkserver)", hs_ms);
    else
      snprintf(base, sizeof(base),
               "forkserver handshake failed: incomplete or closed status "
               "frame before hello");

    /* Report why the server went away, if it did. */

    if (waitpid(pid, &status, WNOHANG) == pid) {

      if (WIFEXITED(status))
        snprintf(extra, sizeof(extra),
                 " (server exited with status %d; target could not be "
                 "executed or crashed during initialization)",
                 WEXITSTATUS(status));
      else if (WIFSIGNALED(status))
        snprintf(extra, sizeof(extra),
                 " (server killed by signal %d during initialization)",
                 WTERMSIG(status));

    }

    set_err(r, "%s%s", base, extra);
    snprintf(g_start_err, sizeof(g_start_err), "%s", r->err);

    afl_runner_close(r);
    return NULL;

  }

  /* The hello payload is four bytes in the upstream protocol; its value is
     not meaningful (the runtime sends static zero bytes). */

  g_atexit_runner = r;
  atexit(afl_runner_atexit_trampoline);

  return r;

fail:

  if (in_fd >= 0) close(in_fd);

fail_pipes:

  if (st_pipe[0] >= 0) close(st_pipe[0]);
  if (st_pipe[1] >= 0) close(st_pipe[1]);
  if (ctl_pipe[0] >= 0) close(ctl_pipe[0]);
  if (ctl_pipe[1] >= 0) close(ctl_pipe[1]);

  return NULL;

}


static void afl_runner_atexit_trampoline(void) {

  if (g_atexit_runner) afl_runner_close(g_atexit_runner);

}


afl_run_rc afl_runner_run(afl_runner *r, const u8 *data, u32 len,
                          afl_run_outcome *out) {

  struct timespec start;
  u32 budget;
  u32 word = 0;
  int timed_out = 0;
  int rr;
  pid_t pid;

  if (out) memset(out, 0, sizeof(*out));

  if (!r || r->closed || !out) {

    if (r) set_err(r, "runner is not active");
    else   set_err(NULL, "runner is NULL");
    return AFL_RUN_PROTOCOL;

  }

  r->err[0] = 0;
  budget = r->cfg.timeout_ms;

  if (clock_gettime(CLOCK_MONOTONIC, &start) != 0)
    memset(&start, 0, sizeof(start));

  /* Deliver the candidate into the stable stdin file.  The tool's rewrite
     descriptor and the server's fd 0 (inherited by every candidate) share
     one open file description, so offsets are shared: the previous round's
     reader left the offset at EOF.  Truncate, rewind to 0 BEFORE writing
     (otherwise the write lands past the old offset and leaves a zero-filled
     hole that the next target would read as a stale prefix), write the exact
     bytes, then rewind again so the candidate starts at offset 0 and sees
     EOF at exactly len bytes. */

  if (r->in_fd >= 0) {

    if (ftruncate(r->in_fd, 0) != 0) {

      set_err(r, "ftruncate(input) failed: %s", strerror(errno));
      return AFL_RUN_SETUP;

    }

    if (lseek(r->in_fd, 0, SEEK_SET) == (off_t)-1) {

      set_err(r, "lseek(input) before write failed: %s", strerror(errno));
      return AFL_RUN_SETUP;

    }

    if (len && write_full(r->in_fd, data, len) != 0) {

      set_err(r, "write(input) failed: %s", strerror(errno));
      return AFL_RUN_SETUP;

    }

    if (lseek(r->in_fd, 0, SEEK_SET) == (off_t)-1) {

      set_err(r, "lseek(input) after write failed: %s", strerror(errno));
      return AFL_RUN_SETUP;

    }

  }

  /* Request a candidate.  The command word tells the runtime whether the
     previous round was killed by our timeout (persistent stop race). */

  word = r->prev_killed;

  if (write_full(r->ctl_fd, &word, sizeof(word)) != 0) {

    set_err(r, "unable to send forkserver request: %s", strerror(errno));
    return AFL_RUN_PROTOCOL;

  }

  /* PID frame. */

  rr = read_word_deadline(r->st_fd, &word, budget, &timed_out);

  if (rr < 0) {

    set_err(r, "incomplete PID frame from forkserver "
               "(connection closed or short frame)");
    return AFL_RUN_PROTOCOL;

  }

  if (rr == 1) {

    set_err(r, "forkserver did not report a child PID within %u ms",
            budget);
    return AFL_RUN_PROTOCOL;

  }

  pid = (pid_t)(s32)word;

  if (pid <= 0) {

    set_err(r, "forkserver reported invalid PID %u", word);
    return AFL_RUN_PROTOCOL;

  }

  r->target_pid = pid;
  if (r->active_pid) *(r->active_pid) = (s32)pid;
  out->target_pid = pid;

  /* Status frame, bounded by whatever remains of this round's budget. */

  {
    u32 used = elapsed_ms(&start);
    u32 remaining = budget - MIN(budget, used);

    rr = read_word_deadline(r->st_fd, &word, remaining, &timed_out);

    if (rr < 0) {

      set_err(r, "incomplete status frame from forkserver "
                 "(connection closed or short frame)");
      return AFL_RUN_PROTOCOL;

    }

    if (rr == 1) {

      /* Deadline expired: kill the live candidate.  In normal mode the
         server's waitpid() then returns and it relays the termination
         status; in persistent mode the same handles a child stuck inside
         the loop body.  If the boundary-stop frame was already queued, the
         drain below consumes it and the prev_killed command on the next
         round lets the server reap a stopped child caught in the race. */

      out->timed_out = 1;

      if (kill(pid, SIGKILL) < 0 && errno != ESRCH) {

        set_err(r, "kill(%d, SIGKILL) failed: %s", (int)pid,
                strerror(errno));
        return AFL_RUN_PROTOCOL;

      }

      /* Synchronise the protocol by consuming the frame the server sends
         in response (or the already-queued boundary status).  A missing
         frame means the protocol is desynchronised and continuing is
         unsafe. */

      {
        u32 drained = 0;
        int to2 = 0;

        if (read_word_deadline(r->st_fd, &drained, 5000, &to2) != 0 ||
            to2) {

          set_err(r, "forkserver did not relay status after timeout kill");
          return AFL_RUN_PROTOCOL;

        }

        word = drained;

      }

      r->prev_killed = 1;

    } else {

      r->prev_killed = 0;

    }

  }

  out->wait_status = (int)word;
  out->stopped    = WIFSTOPPED(out->wait_status);

  /* A persistent boundary stop is a completed round, not a crash. */

  return AFL_RUN_OK;

}


void afl_runner_close(afl_runner *r) {

  if (!r || r->closed) return;

  r->closed = 1;

  if (g_atexit_runner == r) g_atexit_runner = NULL;

  /* Reclaim the candidate first (it is a child of the server, not of us),
     then the server we forked.  These are the processes this runner
     started; the tool's own direct-exec children are managed separately. */

  if (r->target_pid > 0) kill(r->target_pid, SIGKILL);
  if (r->server_pid > 0) kill(r->server_pid, SIGKILL);

  if (r->server_pid > 0) {

    /* The server normally reaps its candidate; this wait reaps the server
       itself (and returns ECHILD if it was already reaped elsewhere). */

    waitpid(r->server_pid, NULL, 0);

  }

  if (r->ctl_fd >= 0) close(r->ctl_fd);
  if (r->st_fd     >= 0) close(r->st_fd);
  if (r->in_fd     >= 0) close(r->in_fd);

  free(r);

}
