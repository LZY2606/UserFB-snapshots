/* rtime: run a command and report instructions retired and peak RSS on stderr.
 * usage: rtime <prog> [args...]   (stdout/stderr of the child pass through)
 * macOS: waitid(WNOWAIT) lets us read the child's final counters just after
 * it exits but before it is reaped.
 * Linux: wait4() gives RSS; instruction count unavailable here (prints 0).
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>
#ifdef __APPLE__
#include <libproc.h>
#endif

int main(int argc, char **argv)
{
	pid_t pid;
	struct rusage ru;
	int status = 0;
	unsigned long long instr = 0;

	if (argc < 2) { fprintf(stderr, "usage: rtime prog [args...]\n"); return 2; }
	pid = fork();
	if (pid == 0) {
		execvp(argv[1], argv + 1);
		perror("execvp");
		_exit(127);
	}
#ifdef __APPLE__
	{
		siginfo_t si;
		struct rusage_info_v4 ri;
		for (;;) {
			if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0)
				instr = ri.ri_instructions;
			si.si_pid = 0;
			if (waitid(P_PID, pid, &si, WEXITED | WNOHANG | WNOWAIT) == 0 && si.si_pid == pid)
				break;
			usleep(50);
		}
		if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0)
			instr = ri.ri_instructions;
		waitpid(pid, &status, 0);
	}
#else
	wait4(pid, &status, 0, &ru);
#endif
	getrusage(RUSAGE_CHILDREN, &ru);
	fprintf(stderr, "instr_retired: %llu\n", instr);
#ifdef __APPLE__
	fprintf(stderr, "maxrss_kb: %ld\n", ru.ru_maxrss / 1024);
#else
	fprintf(stderr, "maxrss_kb: %ld\n", ru.ru_maxrss);
#endif
	return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
