#ifndef MSXPROF_H
#define MSXPROF_H

#ifdef MSX_PROF
struct MsxProf {
    long expr_eval;      /* mathexpr_eval() invocations */
    long expr_nodes;     /* postfix nodes walked */
    long var_calls;      /* opcode-8 variable lookups */
    long rhs_pipe;       /* getPipeDcDt invocations */
    long rhs_tank;       /* getTankDcDt invocations */
    long equil_pipe;     /* pipe Newton equilibrium solves */
    long equil_tank;     /* tank Newton equilibrium solves */
    long newton_iters;   /* Newton-Raphson iterations */
    long jac_calls;      /* generic jacobian() invocations */
    long jac_func_calls; /* residual funcs invoked from jacobian() */
    long ros_calls;      /* ros2_integrate invocations */
    long ros_attempts;   /* ROS2 inner step attempts */
    long ros_accept;     /* accepted ROS2 steps */
    long ros_reject;     /* rejected ROS2 steps */
    long ros_nfcn;       /* RHS calls counted inside ros2_integrate */
    long fast_calls;     /* msxfast_eval invocations */
    long fast_nodes;     /* bytecode instructions walked by msxfast_eval */
};
extern struct MsxProf MP;
#define MP_INC(field) (MP.field++)
void msxprof_dump(void);
#else
#define MP_INC(field) ((void)0)
#endif

#endif
