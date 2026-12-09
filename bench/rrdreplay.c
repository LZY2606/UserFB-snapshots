/*
 * rrdreplay: replays two synthetic collector feeds through librrd and prints
 * what ends up in the archives.
 *
 *   ./rrdreplay            both feeds
 *   ./rrdreplay load       10 s step gauge, jittered sub-second sampling
 *   ./rrdreplay backfill   1 s step file updated again after a 30 day outage
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/time.h>
#include <sys/resource.h>
#include "rrd.h"

static double cpu_seconds(void)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 +
        ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

/* deterministic generator so every run sees the same feed */
static unsigned long long rng_state = 88172645463325252ULL;
static double rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (rng_state >> 11) * (1.0 / 9007199254740992.0);
}

static int update1(const char *file, const char *arg)
{
    const char *argv[1] = { arg };
    if (rrd_updatex_r(file, NULL, 0, 1, argv) != 0) {
        fprintf(stderr, "update %s: %s\n", arg, rrd_get_error());
        rrd_clear_error();
        return -1;
    }
    return 0;
}

static int feed_load(void)
{
    const char *file = "replay_load.rrd";
    const char *def[] = { "DS:load:GAUGE:600:U:U", "RRA:AVERAGE:0.5:1:20000",
        "RRA:AVERAGE:0.5:6:4000" };
    time_t start = 1800000000;
    double t = start;
    char buf[128];
    int n = 0;

    remove(file);
    if (rrd_create_r(file, 10, start, 3, def) != 0) {
        fprintf(stderr, "create: %s\n", rrd_get_error());
        return 1;
    }
    /* the probe reports a constant 100.0; timestamps carry the
     * collector's sub-second clock (1/64 s ticks), some samples are lost
     * and the collector sometimes stalls for a few steps */
    while (t < start + 86400) {
        double r = rnd();
        if (r < 0.03)
            t += 10 * (1 + (int) (rnd() * 3)) + floor(rnd() * 640) / 64.0;
        else
            t += (32 + floor(rnd() * 128)) / 64.0;
        snprintf(buf, sizeof buf, "%.6f:%s", t, rnd() < 0.1 ? "U" : "100");
        if (update1(file, buf) != 0)
            return 1;
        n++;
    }

    {
        time_t s = start, e = start + 86400 - 600;
        unsigned long step = 10, dsc, i, rows, off = 0, unknown = 0;
        char **names;
        rrd_value_t *data, mn = INFINITY, mx = -INFINITY;

        if (rrd_fetch_r(file, "AVERAGE", &s, &e, &step, &dsc, &names, &data) != 0) {
            fprintf(stderr, "fetch: %s\n", rrd_get_error());
            return 1;
        }
        rows = (e - s) / step;
        for (i = 0; i < rows; i++) {
            double v = data[i];
            if (isnan(v)) {
                unknown++;
                continue;
            }
            if (v < mn) mn = v;
            if (v > mx) mx = v;
            if (fabs(v - 100.0) > 0.01)
                off++;
        }
        printf("[load] %d updates, %lu PDPs of a constant 100.0 signal: "
               "min %.4f max %.4f, %lu PDPs off by more than 0.01, %lu unknown\n",
               n, rows, mn, mx, off, unknown);
        free(names[0]);
        free(names);
        free(data);
    }
    return 0;
}

static int feed_backfill(void)
{
    const char *file = "replay_backfill.rrd";
    const char *def[] = { "DS:rx:COUNTER:3000000:U:U", "DS:temp:GAUGE:3000000:U:U",
        "RRA:AVERAGE:0.5:1:86400", "RRA:AVERAGE:0.5:60:10080",
        "RRA:MAX:0.5:60:10080", "RRA:MIN:0.5:60:10080",
        "RRA:AVERAGE:0.5:3600:8760", "RRA:MAX:0.5:3600:8760"
    };
    time_t start = 1800000000;
    char buf[128];
    unsigned long long rx = 1000000;
    double t = start, c0, c1;
    int i;

    remove(file);
    if (rrd_create_r(file, 1, start, 8, def) != 0) {
        fprintf(stderr, "create: %s\n", rrd_get_error());
        return 1;
    }
    for (i = 0; i < 2000; i++) {
        t += 0.25;
        rx += 250;
        snprintf(buf, sizeof buf, "%.2f:%llu:21.5", t, rx);
        if (update1(file, buf) != 0)
            return 1;
    }
    /* agent comes back after a 30 day outage with its buffered totals */
    t += 30 * 86400;
    rx += 30ULL * 86400 * 1000;
    snprintf(buf, sizeof buf, "%.2f:%llu:21.5", t, rx);
    c0 = cpu_seconds();
    if (update1(file, buf) != 0)
        return 1;
    c1 = cpu_seconds();
    printf("[backfill] update closing a 30 day gap (%d PDPs, 6 RRAs): %.3f s CPU\n",
           30 * 86400, c1 - c0);
    return 0;
}

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "all";
    int rc = 0;

    if (!strcmp(what, "all") || !strcmp(what, "load"))
        rc |= feed_load();
    if (!strcmp(what, "all") || !strcmp(what, "backfill"))
        rc |= feed_backfill();
    return rc;
}
