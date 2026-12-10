#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <libproc.h>
#include <sys/resource.h>

int main(void)
{
    /* Burn some instructions so counters are nonzero. */
    volatile double s = 0.0;
    for (long i = 0; i < 200000000L; i++) s += (double)i * 1.0000001;

    int flavors[] = { RUSAGE_INFO_V0, RUSAGE_INFO_V1, RUSAGE_INFO_V2,
                      RUSAGE_INFO_V3, RUSAGE_INFO_V4, RUSAGE_INFO_V5,
                      RUSAGE_INFO_CURRENT };
    for (unsigned f = 0; f < sizeof(flavors)/sizeof(flavors[0]); f++) {
        char buf[4096] __attribute__((aligned(16)));
        int r = proc_pid_rusage(getpid(), flavors[f], (rusage_info_t)buf);
        printf("flavor=%d r=%d\n", flavors[f], r);
        if (r == 0) {
            rusage_info_t ri = (rusage_info_t)buf;
            /* Dump first 256 bytes as uint64 words to spot counters. */
            uint64_t *w = (uint64_t*)buf;
            for (int i = 0; i < 48; i++) {
                if (w[i] != 0) printf("  off=%3d w=%2d val=%llu\n", i*8, i,
                                      (unsigned long long)w[i]);
            }
        }
    }
    printf("s=%g\n", s);
    return 0;
}
