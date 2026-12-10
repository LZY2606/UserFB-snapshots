#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>
#include <libproc.h>
#include <sys/resource.h>

static double now_s(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(void)
{
    double t0 = now_s();
    volatile double s = 0.0;
    for (long i = 0; i < 200000000L; i++) s += (double)i * 1.0000001;
    double t1 = now_s();

    struct rusage_info_v6 ri;
    int r = proc_pid_rusage(getpid(), RUSAGE_INFO_V6, (rusage_info_t)&ri);
    printf("r=%d wall=%.3f s=%g sizeof(v6)=%zu\n", r, t1 - t0, s, sizeof(ri));
    printf("off user=%zu sys=%zu\n", offsetof(struct rusage_info_v6, ri_user_time),
           offsetof(struct rusage_info_v6, ri_system_time));
    printf("user=%llu sys=%llu\n",
           (unsigned long long)ri.ri_user_time,
           (unsigned long long)ri.ri_system_time);
    printf("off instr=%zu cycles=%zu\n",
           offsetof(struct rusage_info_v6, ri_instructions),
           offsetof(struct rusage_info_v6, ri_cycles));
    printf("instructions=%llu cycles=%llu\n",
           (unsigned long long)ri.ri_instructions,
           (unsigned long long)ri.ri_cycles);
    return 0;
}
