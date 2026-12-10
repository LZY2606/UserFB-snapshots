/* Differential test: flat bytecode evaluator vs linked-list evaluator.
 * Run with MSX_USE_LINKED=1 for the linked result and without for flat. */
#include <stdio.h>
#include <string.h>
#include "mathexpr.h"

typedef struct Project *MSXproject;

static const char *vnames[64];
static double vvals[64];
static int nv;

int myGetVar(MSXproject m, char *id)
{
    (void)m;
    for (int i = 0; i < nv; i++)
        if (strcmp(vnames[i], id) == 0) return i + 1;
    fprintf(stderr, "unknown var %s\n", id);
    return -1;
}

double myGetVal(MSXproject m, int i)
{
    (void)m;
    if (i >= 1 && i <= nv) return vvals[i - 1];
    return 0.0;
}

static const char *exprs[] = {
    "k1*HOCL*NH3",
    "k2*NH2CL",
    "k3*HOCL*NH2CL",
    "k4*NHCL2",
    "k5*NH2CL*NH2CL",
    "k6*NHCL2*NH3*H",
    "k7*NHCL2*OH",
    "k8*I*NHCL2",
    "k9*I*NH2CL",
    "k10*NH2CL*NHCL2",
    "(2.5e7*H) + (4.0e4*H2CO3) + (800*HCO3)",
    "-a1 + a2 - a3 + a4 + a8",
    "a1 - a2 - a3 + a4 - a5 + a6 - a9 - a10",
    "H*OCL - 3.16E-8*HOCL",
    "H*NH3 - 5.01E-10*NH4",
    "H*CO3 - 5.01E-11*HCO3",
    "H*HCO3 - 5.01E-7*H2CO3",
    "ALK - HCO3 - 2*CO3 - OH + H",
    "H*OH - 1.0E-14",
    "1000*NH2CL",
    "2.5e7*H",
    "-x",
    "x+y*z",
    "(x+y)*(z-w)",
    "x/0.0",
    "sqrt(x)",
    "x^2",
    NULL
};

int main(void)
{
    const char *names[] = {"k1","k2","k3","k4","k5","k6","k7","k8","k9","k10",
                           "HOCL","NH3","NH2CL","NHCL2","I","OCL","NH4","ALK",
                           "H","OH","CO3","HCO3","H2CO3","a1","a2","a3","a4",
                           "a5","a6","a7","a8","a9","a10","x","y","z","w", NULL};
    double vals[] = {1.5e10, 7.6e-2, 1e6, 2.3e-3, 1.0, 2.2e8, 4e5, 1e8, 3e7, 55.0,
                     2.5e-5, 1.2e-5, 4.0e-5, 1.1e-5, 3.0e-9, 3.5e-7, 1.7e-3, 0.004,
                     2.82e-8, 3.55e-7, 1.0e-5, 0.002, 1.1e-4,
                     4.5, 0.003, 0.02, 2.5e-4, 1e-6, 1e-7, 1e-8, 1e-9, 2e-9, 3e-10,
                     2.0, 3.0, 4.0, 5.0};
    for (int i = 0; names[i]; i++) { vnames[nv] = names[i]; vvals[nv] = vals[i]; nv++; }

    for (int e = 0; exprs[e]; e++)
    {
        MathExpr *ex = mathexpr_create(NULL, (char*)exprs[e], myGetVar);
        if (ex == NULL) { printf("EXPR %d PARSE_FAIL: %s\n", e, exprs[e]); continue; }
        double v = mathexpr_eval(NULL, ex, myGetVal);
        printf("%2d [%s] => %.17g (bc=%d)\n", e, exprs[e], v, ex->nbc);
        mathexpr_delete(ex);
    }
    return 0;
}
