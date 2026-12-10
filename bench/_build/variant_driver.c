/*
 * variant_driver.c - second-shape scenario: 1 tank + 6 stagnant pipes with
 * different lengths/diameters and a distinct HOCL/NH3 blend per pipe,
 * qstep typically 600.  Dumps all 5 required species per object as CSV.
 * Usage: variant_driver [rtol] [atol] [hours] [qstep] [solver]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coretoolkit.h"

#define CALL(err, f) (err = ( (err>100) ? (err) : (f) ))
#define HOUR 3600

/* per-pipe initial blends: HOCL, NH3 (distinct ratios) */
static const double P_HOCL[6] = {2.0e-5, 4.5e-5, 1.2e-5, 6.0e-5, 3.0e-5, 8.0e-6};
static const double P_NH3 [6] = {3.0e-5,  6.0e-6, 2.2e-5, 9.0e-6, 1.5e-5, 4.0e-5};
static const double P_LEN [6] = {900, 1400, 700, 1800, 1100, 1600};
static const double P_DIA [6] = {12, 8, 6, 10, 14, 7};

static int chem(MSXproject MSX, const char *solver, const char *rtol,
                const char *atol, const char *qstep)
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
    const char *kn[] = {"k1","k2","k3","k4","k6","k7","k8","k9","k10"};
    double kv[] = {1.5e10,7.6e-2,1.0e6,2.3e-3,2.2e8,4.0e5,1.0e8,3.0e7,55.0};
    for (int i = 0; i < 9; i++) CALL(err, MSX_addCoefficeint(MSX, PARAMETER, (char*)kn[i], kv[i]));
    CALL(err, MSX_addTerm(MSX, "k5", "(2.5e7*H) + (4.0e4*H2CO3) + (800*HCO3)"));
    const char *tn[] = {"a1","a2","a3","a4","a5","a6","a7","a8","a9","a10"};
    const char *te[] = {"k1*HOCL*NH3","k2*NH2CL","k3*HOCL*NH2CL","k4*NHCL2",
                        "k5*NH2CL*NH2CL","k6*NHCL2*NH3*H","k7*NHCL2*OH",
                        "k8*I*NHCL2","k9*I*NH2CL","k10*NH2CL*NHCL2"};
    for (int i = 0; i < 10; i++) CALL(err, MSX_addTerm(MSX, (char*)tn[i], (char*)te[i]));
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
    const char *qstep = argc > 4 ? argv[4] : "600";
    const char *solver = argc > 5 ? argv[5] : "ROS2";
    int err = 0;
    MSXproject MSX;
    CALL(err, MSX_open(&MSX));
    CALL(err, MSX_setFlowFlag(MSX, GPM));
    CALL(err, MSX_setTimeParameter(MSX, DURATION, hours * HOUR));
    CALL(err, MSX_setTimeParameter(MSX, HYDSTEP, hours * HOUR));
    CALL(err, MSX_setTimeParameter(MSX, QUALSTEP, atoi(qstep)));
    CALL(err, MSX_setTimeParameter(MSX, REPORTSTEP, HOUR));
    CALL(err, MSX_setTimeParameter(MSX, REPORTSTART, 0));
    CALL(err, MSX_setTimeParameter(MSX, PATTERNSTEP, HOUR));
    CALL(err, MSX_setTimeParameter(MSX, PATTERNSTART, 0));

    CALL(err, MSX_addTank(MSX, "T1", 20000.0, 0, 40000.0));
    char nodeid[8], linkid[8];
    for (int i = 0; i < 6; i++) {
        snprintf(nodeid, sizeof nodeid, "N%d", i + 1);
        CALL(err, MSX_addNode(MSX, nodeid));
    }
    for (int i = 0; i < 6; i++) {
        const char *up = (i == 0) ? "T1" : "";
        char upbuf[8];
        if (i == 0) { strcpy(upbuf, "T1"); up = upbuf; }
        else { snprintf(upbuf, sizeof upbuf, "N%d", i); up = upbuf; }
        snprintf(linkid, sizeof linkid, "M%d", i + 1);
        snprintf(nodeid, sizeof nodeid, "N%d", i + 1);
        CALL(err, MSX_addLink(MSX, linkid, (char*)up, nodeid, P_LEN[i], P_DIA[i], 100));
    }
    CALL(err, chem(MSX, solver, rtol, atol, qstep));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "ALK", 0.004, ""));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "H", 2.82e-8, ""));
    CALL(err, MSX_addQuality(MSX, "GLOBAL", "NH2CL", 4.0e-5, ""));
    for (int i = 0; i < 6; i++) {
        snprintf(linkid, sizeof linkid, "M%d", i + 1);
        CALL(err, MSX_addQuality(MSX, "LINK", "HOCL", P_HOCL[i], linkid));
        CALL(err, MSX_addQuality(MSX, "LINK", "NH3", P_NH3[i], linkid));
    }
    CALL(err, MSX_addQuality(MSX, "NODE", "HOCL", 3.0e-5, "T1"));
    CALL(err, MSX_addQuality(MSX, "NODE", "NH3", 1.2e-5, "T1"));
    CALL(err, MSX_init(MSX));
    int nn = 7, nl = 6;
    float dem[8] = {0,0,0,0,0,0,0,0}, head[8] = {100,100,100,100,100,100,100,100};
    float flow[8] = {0,0,0,0,0,0};
    CALL(err, MSX_setHydraulics(MSX, dem, head, flow));
    if (err) { printf("SETUP_ERROR %d\n", err); return 1; }

    const char *specs[5] = {"NH2CL","NHCL2","HOCL","NH3","I"};
    printf("hour");
    for (int o = 0; o < 7; o++) {
        const char *id = (o == 0) ? "T1" : "";
        char buf[8];
        if (o > 0) { snprintf(buf, sizeof buf, "M%d", o); id = buf; }
        for (int s = 0; s < 5; s++) printf(",%s_%s", id, specs[s]);
    }
    printf("\n");

    long t = 0, tleft = 1, nextrep = HOUR;
    while (tleft > 0 && err == 0) {
        CALL(err, MSX_step(MSX, &t, &tleft));
        if (err == 0 && t >= nextrep) {
            printf("%ld", t / HOUR);
            for (int o = 0; o < 7; o++) {
                int otype = (o == 0) ? NODE : LINK;
                char idbuf[8];
                const char *id = (o == 0) ? "T1" : idbuf;
                if (o > 0) snprintf(idbuf, sizeof idbuf, "M%d", o);
                for (int s = 0; s < 5; s++) {
                    double v = 0;
                    MSX_getQualityByID(MSX, otype, (char*)id, (char*)specs[s], &v);
                    printf(",%.17e", v);
                }
            }
            printf("\n");
            nextrep += HOUR;
        }
    }
    if (err) printf("RUN_ERROR %d at t=%ld\n", err, t);
    MSX_close(MSX);
    return err ? 1 : 0;
}
