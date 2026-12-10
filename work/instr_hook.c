/*
 * instr_hook.c - optional measurement hook linked ONLY into local profiling
 * builds of the unchanged bench driver.  A destructor reports the process's
 * retired-instruction and cycle counters from proc_pid_rusage.  It is never
 * part of the shipped bench/run.sh build or the MSX core library.
 */
#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <libproc.h>
#include <sys/resource.h>

__attribute__((destructor))
static void msx_prof_report(void)
{
    struct rusage_info_v6 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, (rusage_info_t)&ri) == 0) {
        fprintf(stderr, "PROF instructions_retired=%llu cycles=%llu "
                        "user_time=%llu sys_time=%llu\n",
                (unsigned long long)ri.ri_instructions,
                (unsigned long long)ri.ri_cycles,
                (unsigned long long)ri.ri_user_time,
                (unsigned long long)ri.ri_system_time);
    } else {
        fprintf(stderr, "PROF proc_pid_rusage failed\n");
    }
}
