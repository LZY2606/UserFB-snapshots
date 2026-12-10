#include <execinfo.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdint.h>
#include <ucontext.h>
#include <mach/arm/thread_status.h>

static void crash_handler(int sig, siginfo_t *si, void *uctx) {
    ucontext_t *uc = (ucontext_t *)uctx;
    uintptr_t pc = 0, lr = 0;
    if (uc) {
#if defined(__arm64__)
        pc = (uintptr_t)uc->uc_mcontext->__ss.__pc;
        lr = (uintptr_t)uc->uc_mcontext->__ss.__lr;
#endif
    }
    dprintf(2, "=== CRASH signal %d si_addr=%p pc=%p lr=%p\n",
            sig, si ? si->si_addr : NULL, (void *)pc, (void *)lr);
    void *bt[80];
    int n = backtrace(bt, 80);
    backtrace_symbols_fd(bt, n, 2);
    _exit(139);
}

__attribute__((constructor)) static void install_crash_handler(void) {
    struct sigaction sa;
    sa.sa_sigaction = crash_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    signal(SIGABRT, SIG_DFL);
}
