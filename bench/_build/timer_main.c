/*
 * timer_main.c - runs stagnant_bench's main() K times in one process and
 * reports process CPU time.  Used only for local performance measurement;
 * the official bench/stagnant_bench.c and bench/run.sh are untouched.
 *
 * Build with stagnant_bench.c compiled with -Dmain=stagnant_bench_main.
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/resource.h>

int stagnant_bench_main(int argc, char **argv);

static double now_cpu(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}

int main(int argc, char **argv)
{
    int K = (argc > 1) ? atoi(argv[1]) : 20;
    const char *rtol = (argc > 2) ? argv[2] : "0.0001";
    const char *atol = (argc > 3) ? argv[3] : "1.0e-8";
    const char *hours = (argc > 4) ? argv[4] : "12";
    const char *qstep = (argc > 5) ? argv[5] : "300";
    char *a[] = {"stagnant_bench", (char*)rtol, (char*)atol,
                 (char*)hours, (char*)qstep, NULL};

    if (freopen("/dev/null", "w", stdout) == NULL) {
        fprintf(stderr, "freopen failed\n");
        return 2;
    }

    double t0 = now_cpu();
    int rc = 0;
    for (int k = 0; k < K; k++) {
        rc = stagnant_bench_main(5, a);
        if (rc != 0) {
            fprintf(stderr, "bench returned %d on repeat %d\n", rc, k);
            return 1;
        }
    }
    double t1 = now_cpu();

    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    fprintf(stderr,
            "K=%d args=%s %s %s %s cpu_total=%.4f s cpu_per_run=%.5f s "
            "rusage_user=%.4f sys=%.4f\n",
            K, rtol, atol, hours, qstep, t1 - t0, (t1 - t0) / K,
            ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6,
            ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6);
    return 0;
}
