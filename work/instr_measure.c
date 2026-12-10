/*
 * instr_measure.c - run a child process and report retired instructions /
 * cycles via proc_pid_rusage(RUSAGE_INFO_V6).  Used only for local
 * performance verification; the shipped benchmark driver is untouched.
 *
 * usage: instr_measure <prog> [args...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/wait.h>
#include <time.h>
#include <libproc.h>
#include <sys/resource.h>

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s <prog> [args...]\n", argv[0]); return 2; }

    double t0 = now_s();
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 2; }
    if (pid == 0) {
        execv(argv[1], &argv[1]);
        perror("execv");
        _exit(127);
    }

    int status = 0;
    struct rusage_info_v6 ri;
    int got = 0;
    for (;;) {
        siginfo_t si;
        int r = waitid(P_PID, (id_t)pid, &si, WNOHANG | WNOWAIT);
        if (r == 0 && si.si_pid == pid) {
            int rr = proc_pid_rusage(pid, RUSAGE_INFO_V6, (rusage_info_t)&ri);
            if (rr == 0) got = 1;
            waitpid(pid, &status, 0);   /* reap */
            break;
        }
        if (r < 0) { perror("waitid"); return 2; }
        struct timespec ts = { 0, 2 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    double t1 = now_s();

    if (WIFEXITED(status)) {
        fprintf(stderr, "child exit=%d\n", WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        fprintf(stderr, "child killed by signal %d\n", WTERMSIG(status));
    }

    fprintf(stderr, "wall=%.4f s\n", t1 - t0);
    if (got) {
        fprintf(stderr, "instructions_retired=%llu\n",
                (unsigned long long)ri.ri_instructions);
        fprintf(stderr, "cycles_elapsed=%llu\n",
                (unsigned long long)ri.ri_cycles);
        fprintf(stderr, "user_ns-ish=%llu sys=%llu\n",
                (unsigned long long)ri.ri_user_time,
                (unsigned long long)ri.ri_system_time);
    } else {
        fprintf(stderr, "proc_pid_rusage failed\n");
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
