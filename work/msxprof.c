#include <stdio.h>
#include "msxprof.h"

#ifdef MSX_PROF
struct MsxProf MP;

__attribute__((destructor))
static void msxprof_dump_atexit(void)
{
    fprintf(stderr,
        "PROFCOUNTERS expr_eval=%ld expr_nodes=%ld var_calls=%ld\n"
        "  rhs_pipe=%ld rhs_tank=%ld equil_pipe=%ld equil_tank=%ld\n"
        "  newton_iters=%ld jac_calls=%ld jac_func_calls=%ld\n"
        "  ros_calls=%ld ros_attempts=%ld ros_accept=%ld ros_reject=%ld ros_nfcn=%ld\n"
        "  fast_calls=%ld fast_nodes=%ld\n",
        MP.expr_eval, MP.expr_nodes, MP.var_calls,
        MP.rhs_pipe, MP.rhs_tank, MP.equil_pipe, MP.equil_tank,
        MP.newton_iters, MP.jac_calls, MP.jac_func_calls,
        MP.ros_calls, MP.ros_attempts, MP.ros_accept, MP.ros_reject, MP.ros_nfcn,
        MP.fast_calls, MP.fast_nodes);
}
#endif
