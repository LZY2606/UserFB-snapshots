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
   american fuzzy lop - shared forkserver execution backend
   -------------------------------------------------------

   afl-tmin and afl-analyze historically re-executed the target for every
   candidate.  When the target is linked against the LLVM (or equivalent)
   AFL runtime it already speaks the forkserver protocol over the fixed
   descriptors FORKSRV_FD / FORKSRV_FD + 1 and publishes coverage in the
   shared bitmap passed through __AFL_SHM_ID.

   This module is a small, self-contained client for that protocol.  Each
   tool process starts exactly one forkserver (the target itself, exec'd
   once); every candidate is then served by a fork() from that server, and
   persistent-mode targets are resumed at their __AFL_LOOP() boundary with
   SIGCONT instead of being re-created.

   The wire protocol, the environment variables and the coverage map layout
   are deliberately unchanged from afl-fuzz / llvm_mode/afl-llvm-rt.o.c.
*/

#ifndef _HAVE_AFL_TOOL_RUNNER_H
#define _HAVE_AFL_TOOL_RUNNER_H

#include "types.h"

#include <sys/types.h>

/* Result of a single candidate execution. */

typedef struct {

  int      wait_status;   /* Raw wait(2) status frame relayed by the server  */
  pid_t    target_pid;    /* PID of the process that actually ran the input  */
  u8       timed_out;     /* The per-candidate deadline expired and the
                             candidate was killed with SIGKILL              */
  u8       stopped;       /* wait_status is WIFSTOPPED(): the target reached
                             a persistent-loop boundary.  This is a completed
                             run, never a crash.                            */

} afl_run_outcome;

/* Return code for afl_runner_run().  Anything other than AFL_RUN_OK is a
   hard protocol/setup failure: callers must abort the tool instead of
   pretending the target exited normally or falling back to execve(). */

typedef enum {

  AFL_RUN_OK = 0,         /* A complete status frame was received          */
  AFL_RUN_PROTOCOL = 2,   /* Short frame, bad PID, peer closed the pipes,
                             desynchronised protocol or deadline failure    */
  AFL_RUN_SETUP = 3       /* pipe()/fork()/file setup failure              */

} afl_run_rc;

typedef struct afl_runner afl_runner;

/* Configuration for afl_runner_start().  All pointers are owned by the
   caller and must remain valid for the lifetime of the runner. */

typedef struct {

  const char   *target_path;   /* Resolved executable path for execv()     */
  char        **argv;          /* Target argv (argv[0] follows the usual
                                  convention; execv uses target_path)       */
  u32           timeout_ms;    /* Per-candidate timeout, i.e. the -t value  */
  u64           mem_limit_mb;  /* -m memory limit in MB; 0 disables it      */

  /* When non-NULL, the runner creates and owns a stable regular file at this
     path, rewrites it for every candidate (truncate + write + seek 0) and
     wires the forkserver's stdin to it.  This is the default "read from
     stdin" path.  When NULL the server's stdin is connected to /dev/null;
     candidates are then delivered through a file path substituted into
     argv (-f / @@), exactly as in direct execution mode. */

  const char   *stdin_path;

  /* If non-NULL, updated with the live candidate PID as soon as the server
     reports it, so the tool's own signal handlers can kill the right
     process on Ctrl-C. */

  volatile s32 *active_pid;

} afl_run_cfg;

/* Start the single forkserver and wait for its four-byte hello.  The
   handshake deadline is timeout_ms * FORK_WAIT_MULT (the same ten-fold
   allowance afl-fuzz uses).  Returns NULL on failure; inspect
   afl_runner_error(NULL) for the reason. */

afl_runner *afl_runner_start(const afl_run_cfg *cfg);

/* Run one candidate.  In stdin mode the bytes in (data, len) are written
   to the stable input file before the protocol request is sent; in file mode
   the caller is responsible for having written the candidate to the path
   referenced by argv.  On success fills *out and returns AFL_RUN_OK.  On
   failure returns AFL_RUN_PROTOCOL/AFL_RUN_SETUP; the runner is left in a
   state that must be torn down (the caller should exit). */

afl_run_rc afl_runner_run(afl_runner *r, const u8 *data, u32 len,
                          afl_run_outcome *out);

/* Kill the server and any still-live candidate, reap what is ours, close
   all pipe/file descriptors and release the runner.  Idempotent.  Also
   registered with atexit() by afl_runner_start(). */

void afl_runner_close(afl_runner *r);

/* Human-readable description of the last error for this runner, or of the
   most recent start failure when r is NULL. */

const char *afl_runner_error(const afl_runner *r);

/* PID of the forkserver process (the exec'd target), or -1. */

pid_t afl_runner_server_pid(const afl_runner *r);

#endif /* !_HAVE_AFL_TOOL_RUNNER_H */
