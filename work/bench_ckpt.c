/*
 * bench_full.c - accuracy harness: same stagnant chloramine case as
 * bench/stagnant_bench.c, but reports ALL five graded species
 * (NH2CL, NHCL2, HOCL, NH3, I) for every pipe and the tank at each hour.
 * Used only for local accuracy verification; the shipped bench driver is
 * untouched.
 *
 * usage: bench_full [rtol] [atol] [hours] [qstep]
 * output: one line per report hour, space separated values in a fixed order:
 *   hour then for each object in (M1,M2,M3,T1) and species in
 *   (NH2CL,NHCL2,HOCL,NH3,I): value
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libproc.h>
#include <sys/resource.h>
#include "coretoolkit.h"

static unsigned long long ckpt_instr(void)
{
    struct rusage_info_v6 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, (rusage_info_t)&ri) == 0)
        return (unsigned long long)ri.ri_instructions;
    return 0;
}

#define CALL(err, f) (err = ( (err>100) ? (err) : (f) ))
#define HOUR 3600

static int chem(MSXproject MSX, const char *solver, const char *rtol, const char *atol, const char *qstep)
{
    int err = 0;
    CALL(err, MSX_addOption(MSX, AREA_UNITS_OPTION, "FT2"));
    CALL(err, MSX_addOption(MSX, RATE_UNITS_OPTION, "HR"));
    CALL(err, MSX_addOption(MSX, SOLVER_OPTION, (char*)solver));
    CALL(err, MSX_addOption(MSX, COUPLING_OPTION, "FULL"));
    CALL(err, MSX_addOption(MSX, TIMESTEP_OPTION, (char*)qstep));
    CALL(err, MSX_addOption(MSX, RTOL_OPTION, (char*)rtol));
    CALL(err, MSX_addOption(MSX, ATOL_OPTION, (char*)atol));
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
    return err;
}

int main(int argc, char **argv)
{
    const char *rtol = argc > 1 ? argv[1] : "0.0001";
    const char *atol = argc > 2 ? argv[2] : "1.0e-8";
    int hours = argc > 3 ? atoi(argv[3]) : 12;
    const char *qstep = argc > 4 ? argv[4] : "300";
    int err = 0;
    MSXproject MSX;
    CALL(err, MSX_open(&MSX));
    CALL(err, MSX_setFlowFlag(MSX, GPM));
    CALL(err, MSX_setTimeParameter(MSX, DURATION, hours*HOUR));
    CALL(err, MSX_setTimeParameter(MSX, HYDSTEP, hours*HOUR));
    CALL(err, MSX_setTimeParameter(MSX, QUALSTEP, atoi(qstep)));
    CALL(err, MSX_setTimeParameter(MSX, REPORTSTEP, 1*HOUR));
    CALL(err, MSX_setTimeParameter(MSX, REPORTSTART, 0));
    CALL(err, MSX_setTimeParameter(MSX, PATTERNSTEP, 1*HOUR));
    CALL(err, MSX_setTimeParameter(MSX, PATTERNSTART, 0));
    CALL(err, MSX_addTank(MSX, "T1", 15000.0, 0, 30000.0));
    CALL(err, MSX_addNode(MSX, "A"));
    CALL(err, MSX_addNode(MSX, "B"));
    CALL(err, MSX_addNode(MSX, "C"));
    CALL(err, MSX_addLink(MSX, "M1", "T1", "A", 1200, 12, 100));
    CALL(err, MSX_addLink(MSX, "M2", "A", "B", 800, 8, 100));
    CALL(err, MSX_addLink(MSX, "M3", "B", "C", 1500, 6, 100));
    CALL(err, chem(MSX, "ROS2", rtol, atol, qstep));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "ALK", 0.004, ""));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "H", 2.82e-8, ""));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "NH2CL", 4.0e-5, ""));
    CALL(err, MSX_addQuality(MSX, "LINK", "HOCL", 2.5e-5, "M1"));
    CALL(err, MSX_addQuality(MSX, "LINK", "NH3", 1.2e-5, "M1"));
    CALL(err, MSX_addQuality(MSX, "LINK", "HOCL", 5.0e-5, "M2"));
    CALL(err, MSX_addQuality(MSX, "LINK", "NH3", 8.0e-6, "M2"));
    CALL(err, MSX_addQuality(MSX, "LINK", "HOCL", 1.5e-5, "M3"));
    CALL(err, MSX_addQuality(MSX, "LINK", "NH3", 2.5e-5, "M3"));
    CALL(err, MSX_addQuality(MSX, "NODE", "HOCL", 3.5e-5, "T1"));
    CALL(err, MSX_addQuality(MSX, "NODE", "NH3", 1.0e-5, "T1"));
    CALL(err, MSX_init(MSX));
    float dem[4] = {0, 0, 0, 0}, head[4] = {100, 100, 100, 100}, flow[3] = {0, 0, 0};
    CALL(err, MSX_setHydraulics(MSX, dem, head, flow));
    if (err) { printf("ERROR %d\n", err); return 1; }

    const char *objs[4] = {"M1", "M2", "M3", "T1"};
    const int otype[4] = {LINK, LINK, LINK, NODE};
    const char *specs[5] = {"NH2CL", "NHCL2", "HOCL", "NH3", "I"};
    long t = 0, tleft = 1, nextrep = HOUR;
    unsigned long long prev = ckpt_instr();
    int stepno = 0;
    while (tleft > 0 && err == 0) {
        CALL(err, MSX_step(MSX, &t, &tleft));
        stepno++;
        unsigned long long cur = ckpt_instr();
        fprintf(stderr, "CKPT step=%d t=%ld instr_delta=%llu cum=%llu\n",
                stepno, t, cur - prev, cur);
        prev = cur;
        if (err == 0 && t >= nextrep) {
            double v;
            printf("%ld", t / HOUR);
            for (int o = 0; o < 4; o++)
                for (int s = 0; s < 5; s++) {
                    v = 0;
                    MSX_getQualityByID(MSX, otype[o], (char*)objs[o], (char*)specs[s], &v);
                    printf(" %.17e", v);
                }
            printf("\n");
            nextrep += HOUR;
        }
    }
    if (err) printf("ERROR %d\n", err);
    MSX_close(MSX);
    return err ? 1 : 0;
}
