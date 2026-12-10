/* Repeat timer for variant_driver (renamed main = variant_main). */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/resource.h>

int variant_main(int argc, char **argv);

static double now_cpu(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}

int main(int argc, char **argv)
{
    int K = (argc > 1) ? atoi(argv[1]) : 30;
    const char *rtol = argc > 2 ? argv[2] : "0.0001";
    const char *atol = argc > 3 ? argv[3] : "1.0e-8";
    const char *hours = argc > 4 ? argv[4] : "12";
    const char *qstep = argc > 5 ? argv[5] : "600";
    const char *solver = argc > 6 ? argv[6] : "ROS2";
    char *a[] = {"variant_driver", (char*)rtol, (char*)atol, (char*)hours,
                 (char*)qstep, (char*)solver, NULL};
    if (freopen("/dev/null", "w", stdout) == NULL) return 2;
    double t0 = now_cpu();
    for (int k = 0; k < K; k++) {
        int rc = variant_main(6, a);
        if (rc) { fprintf(stderr, "variant rc=%d\n", rc); return 1; }
    }
    double t1 = now_cpu();
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    fprintf(stderr, "VARIANT K=%d %s %s %s %s cpu_per_run=%.5f s user=%.3f\n",
            K, rtol, atol, hours, qstep, (t1 - t0) / K,
            ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6);
    return 0;
}
