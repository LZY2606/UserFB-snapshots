/*
 * equil_probe.c - drive the real MSXchem_equil() path on the EPA chemistry
 * with the M3 (NH3-excess) initial state and print the algebraic closure.
 * Local diagnostics only; not part of the shipped benchmark.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coretoolkit.h"

#define CALL(err, f) (err = ((err>100) ? (err) : (f)))

static int build_chem(MSXproject MSX)
{
    int err = 0;
    CALL(err, MSX_addOption(MSX, AREA_UNITS_OPTION, "FT2"));
    CALL(err, MSX_addOption(MSX, RATE_UNITS_OPTION, "HR"));
    CALL(err, MSX_addOption(MSX, SOLVER_OPTION, "ROS2"));
    CALL(err, MSX_addOption(MSX, COUPLING_OPTION, "FULL"));
    CALL(err, MSX_addOption(MSX, TIMESTEP_OPTION, "300"));
    CALL(err, MSX_addOption(MSX, RTOL_OPTION, "0.0001"));
    CALL(err, MSX_addOption(MSX, ATOL_OPTION, "1.0e-8"));
    CALL(err, MSX_setSize(MSX, SPECIES, 14));
    const char *sp[] = {"HOCL","NH3","NH2CL","NHCL2","I","OCL","NH4","ALK","H","OH","CO3","HCO3","H2CO3"};
    for (int i = 0; i < 13; i++) CALL(err, MSX_addSpecies(MSX, (char*)sp[i], BULK, MOLE, 0.0, 0.0));
    CALL(err, MSX_addSpecies(MSX, "chloramine", BULK, MMOLE, 0.0, 0.0));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k1", 1.5e10));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k2", 7.6e-2));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k3", 1.0e6));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k4", 2.3e-3));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k6", 2.2e8));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k7", 4.0e5));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k8", 1.0e8));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k9", 3.0e7));
    CALL(err, MSX_addCoefficeint(MSX, PARAMETER, "k10", 55.0));
    CALL(err, MSX_addTerm(MSX, "k5", "(2.5e7*H) + (4.0e4*H2CO3) + (800*HCO3)"));
    CALL(err, MSX_addTerm(MSX, "a1", "k1*HOCL*NH3"));
    CALL(err, MSX_addTerm(MSX, "a2", "k2*NH2CL"));
    CALL(err, MSX_addTerm(MSX, "a3", "k3*HOCL*NH2CL"));
    CALL(err, MSX_addTerm(MSX, "a4", "k4*NHCL2"));
    CALL(err, MSX_addTerm(MSX, "a5", "k5*NH2CL*NH2CL"));
    CALL(err, MSX_addTerm(MSX, "a6", "k6*NHCL2*NH3*H"));
    CALL(err, MSX_addTerm(MSX, "a7", "k7*NHCL2*OH"));
    CALL(err, MSX_addTerm(MSX, "a8", "k8*I*NHCL2"));
    CALL(err, MSX_addTerm(MSX, "a9", "k9*I*NH2CL"));
    CALL(err, MSX_addTerm(MSX, "a10", "k10*NH2CL*NHCL2"));
    for (int c = 0; c < 2; c++) {
        int cls = c ? TANK : LINK;
        CALL(err, MSX_addExpression(MSX, cls, RATE, "HOCL", "-a1 + a2 - a3 + a4 + a8"));
        CALL(err, MSX_addExpression(MSX, cls, RATE, "NH3", "-a1 + a2 + a5 - a6"));
        CALL(err, MSX_addExpression(MSX, cls, RATE, "NH2CL", "a1 - a2 - a3 + a4 - a5 + a6 - a9 - a10"));
        CALL(err, MSX_addExpression(MSX, cls, RATE, "NHCL2", "a3 - a4 + a5 - a6 - a7 - a8 - a10"));
        CALL(err, MSX_addExpression(MSX, cls, RATE, "I", "a7 - a8 - a9"));
        CALL(err, MSX_addExpression(MSX, cls, RATE, "H", "0"));
        CALL(err, MSX_addExpression(MSX, cls, RATE, "ALK", "0"));
        CALL(err, MSX_addExpression(MSX, cls, EQUIL, "OCL", "H*OCL - 3.16E-8*HOCL"));
        CALL(err, MSX_addExpression(MSX, cls, EQUIL, "NH4", "H*NH3 - 5.01E-10*NH4"));
        CALL(err, MSX_addExpression(MSX, cls, EQUIL, "CO3", "H*CO3 - 5.01E-11*HCO3"));
        CALL(err, MSX_addExpression(MSX, cls, EQUIL, "H2CO3", "H*HCO3 - 5.01E-7*H2CO3"));
        CALL(err, MSX_addExpression(MSX, cls, EQUIL, "HCO3", "ALK - HCO3 - 2*CO3 - OH + H"));
        CALL(err, MSX_addExpression(MSX, cls, EQUIL, "OH", "H*OH - 1.0E-14"));
        CALL(err, MSX_addExpression(MSX, cls, FORMULA, "chloramine", "1000*NH2CL"));
    }
    CALL(err, MSX_addTank(MSX, "T1", 15000.0, 0, 30000.0));
    CALL(err, MSX_addNode(MSX, "A"));
    CALL(err, MSX_addNode(MSX, "B"));
    CALL(err, MSX_addNode(MSX, "C"));
    CALL(err, MSX_addLink(MSX, "M1", "T1", "A", 1200, 12, 100));
    CALL(err, MSX_addLink(MSX, "M2", "A", "B", 800, 8, 100));
    CALL(err, MSX_addLink(MSX, "M3", "B", "C", 1500, 6, 100));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "ALK", 0.004, ""));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "H", 2.82e-8, ""));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "NH2CL", 4.0e-5, ""));
    CALL(err, MSX_addQuality(MSX, "LINK", "HOCL", 1.5e-5, "M3"));
    CALL(err, MSX_addQuality(MSX, "LINK", "NH3", 2.5e-5, "M3"));
    CALL(err, MSX_init(MSX));
    float dem[4] = {0,0,0,0}, head[4] = {100,100,100,100}, flow[3] = {0,0,0};
    CALL(err, MSX_setHydraulics(MSX, dem, head, flow));
    return err;
}

extern int MSXchem_equil(MSXproject MSX, int zone, double *c);

int main(void)
{
    MSXproject MSX;
    int err = MSX_open(&MSX);
    err = build_chem(MSX);
    if (err) { printf("setup error %d\n", err); return 1; }

    /* M3 initial state in species index order 1..14 */
    double c[15];
    for (int i = 0; i <= 14; i++) c[i] = 0.0;
    c[1] = 1.5e-5;   /* HOCL  */
    c[2] = 2.5e-5;   /* NH3   */
    c[3] = 4.0e-5;   /* NH2CL */
    c[8] = 0.004;    /* ALK   */
    c[9] = 2.82e-8;  /* H     */

    const char *nm[15] = {"","HOCL","NH3","NH2CL","NHCL2","I","OCL","NH4",
                          "ALK","H","OH","CO3","HCO3","H2CO3","chlor"};
    for (int rep = 0; rep < 3; rep++) {
        int rc = MSXchem_equil(MSX, LINK, c);
        printf("rep %d rc=%d\n", rep, rc);
        for (int i = 1; i <= 13; i++)
            printf("  %-7s = %.12e\n", nm[i], c[i]);
        double k5 = 2.5e7*c[9] + 4.0e4*c[13] + 800.0*c[12];
        printf("  k5=%.6e  a5=%.6e\n", k5, k5*c[3]*c[3]);
    }
    MSX_close(MSX);
    return 0;
}
