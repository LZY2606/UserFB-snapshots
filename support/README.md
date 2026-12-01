# support/

This directory contains the build/replay material for the `-F` forkserver
backend added to `afl-tmin` and `afl-analyze`.

Run `sh support/run.sh baseline` to inspect the original direct-execution
production path (this mode builds the tools without the shared runner and
checks that the unmodified option parser rejects `-F`; it is the pre-change
reference run).

After the implementation, run:

```sh
sh support/run.sh target
```

That mode:

1. compiles `afl-tmin` and `afl-analyze` together with the new shared backend
   `afl-tool-runner.c` (and `afl-tool-runner.h`) using `support/file-shm.c`;
2. builds `llvm_mode/afl-llvm-rt.o.c` and the deterministic local target
   `tests/forkserver_target.c`;
3. runs the original direct-mode minimization/analysis on
   `support/baseline-target.c` and checks the minimized byte (`0x41`);
4. runs real `-F` smoke executions and `cmp`s the `-F` minimized output with
   the direct-mode output;
5. builds `support/contract-main.c` + `tests/forkserver_contract.c` and runs
   the five contract cases (`PASS <name>` lines, ending with
   `CONTRACT_CASES=5`):
   - `stdin_replay`      - exact stdin replay across short/identical/empty
                           candidates and deferred `__AFL_DEFER_FORKSRV` init;
   - `file_replay`       - `-f` + `@@`, a literal path argument and the bare
                           `@@` auto-temp file;
   - `persistent_recovery` - `__AFL_LOOP()` process reuse, deterministic
                           timeout/SIGKILL recovery and fresh process identity;
   - `feedback_modes`    - direct vs `-F` parity for tmin normal/`-e`/`-B`/
                           `-x`/`AFL_TMIN_EXACT`, identical analyze reports,
                           and the explicit `-F`/`-Q` error;
   - `protocol_errors`   - deterministic broken peers (EOF/short hello,
                           invalid/short PID, short/EOF status frame) fail
                           explicitly through the runner and the tools.

A short, readable end-to-end demonstration is `sh support/forkserver-example.sh`.

## Files

- `run.sh` - the baseline/target acceptance driver described above.
- `file-shm.c` - portability shim for hosts that deny SysV SHM (`shmat`).
  It implements only the `IPC_PRIVATE` + `shmat` + `IPC_RMID` subset used by
  these programs: separate processes map the same `SHM_ROOT/map-<id>` file
  `MAP_SHARED`. The wire protocol and the `MAP_SIZE` coverage layout are
  unchanged. Build with `shmget/shmat/shmctl` redirected to `check_*`.
  Other commands and the normal `make` build keep using native platform APIs.
- `baseline-target.c` - the original input consumer used by the baseline
  production-path check; linked to the real LLVM runtime.
- `contract-main.c` - small driver that calls the five functions implemented
  in `tests/forkserver_contract.c` with signature
  `int fn(const char *tmin, const char *analyze, const char *target)`; zero
  means the case passed.

The shared client itself lives in the repository root as
`afl-tool-runner.c` / `afl-tool-runner.h` and is linked by both tools (see the
`Makefile` rules for `afl-tmin` and `afl-analyze`). Each tool process starts
exactly one forkserver, speaks the existing 4-byte hello/command/PID/status
frames over descriptors 198/199, reuses stopped persistent targets with
SIGCONT, enforces the `-t` per-round deadline (and a 10x handshake deadline),
rewrites the stable stdin file with truncate/rewind-before-write semantics so
short or empty candidates never see the previous round's tail, and reaps its
server/target and closes all channels on exit or fatal error. `-F` and `-Q`
are rejected together. Without `-F` the tools keep their original
fork/execve path and all command-line/result semantics.
