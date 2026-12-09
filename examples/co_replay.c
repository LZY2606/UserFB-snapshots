/*
 * Replays a synthetic open-loop load run (target rate 1M req/s, latencies in ns)
 * through the coordinated-omission-corrected recording paths and prints the
 * resulting latency distributions side by side:
 *
 *   per-request : hdr_record_corrected_value() once per response
 *   grouped     : identical latencies collapsed to (value, count) and recorded
 *                 with hdr_record_corrected_values()
 *   grouped-mt  : the grouped stream split over 4 threads with the _atomic variant
 *   post-hoc    : raw histogram first, corrected afterwards with
 *                 hdr_add_while_correcting_for_coordinated_omission()
 *
 * Usage: co_replay [seed] [stalls]
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <pthread.h>
#include <time.h>
#include <sys/resource.h>
#include <hdr/hdr_histogram.h>

#define INTERVAL_NS 1000

static uint64_t state;
static uint64_t next_rand(void)
{
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    uint64_t z = state;
    z ^= z >> 31; z *= 0x94d049bb133111ebULL; z ^= z >> 29;
    return z;
}

static double cpu_seconds(void)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + 1e-6 * (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec);
}

struct group { int64_t value; int64_t count; };
struct mt_job { struct hdr_histogram* h; struct group* g; size_t n; int part; };

static void* mt_record(void* arg)
{
    struct mt_job* j = (struct mt_job*)arg;
    size_t i;
    for (i = (size_t)j->part; i < j->n; i += 4)
        hdr_record_corrected_values_atomic(j->h, j->g[i].value, j->g[i].count, INTERVAL_NS);
    return NULL;
}

static void row(const char* name, struct hdr_histogram* h, double cpu)
{
    printf("%-12s total=%-11lld p50=%-11lld p90=%-11lld p99=%-11lld p99.9=%-11lld max=%-11lld cpu=%.3fs\n",
           name, (long long)h->total_count,
           (long long)hdr_value_at_percentile(h, 50.0), (long long)hdr_value_at_percentile(h, 90.0),
           (long long)hdr_value_at_percentile(h, 99.0), (long long)hdr_value_at_percentile(h, 99.9),
           (long long)hdr_max(h), cpu);
}

static int cmp64(const void* a, const void* b)
{
    int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
    return (x > y) - (x < y);
}

int main(int argc, char** argv)
{
    const int64_t highest = INT64_C(3600000000000);
    const size_t n_req = 60000;
    int stalls = argc > 2 ? atoi(argv[2]) : 12;
    size_t n = n_req + (size_t)stalls, i, ng = 0;
    int64_t* lat = malloc(n * sizeof(int64_t));
    struct group* g = malloc(n * sizeof(struct group));
    struct hdr_histogram *per, *grp, *grp_mt, *raw, *post;
    double t;
    pthread_t th[4];
    struct mt_job jobs[4];

    state = (uint64_t)(argc > 1 ? strtoull(argv[1], NULL, 10) : 1);
    for (i = 0; i < n_req; i++)
    {
        /* service time 150us .. ~2ms, reported with microsecond granularity */
        uint64_t r = next_rand();
        int64_t us = 150 + (int64_t)(r % 400) + (int64_t)((r >> 20) % 1500) * (int64_t)((r >> 40) % 2);
        lat[i] = us * 1000;
    }
    for (i = n_req; i < n; i++)
    {
        /* GC / scheduler stalls: 0.4 s .. 3 s */
        int64_t ms = 400 + (int64_t)(next_rand() % 2600);
        lat[i] = ms * 1000000;
    }

    hdr_init(1, highest, 3, &per);
    hdr_init(1, highest, 3, &grp);
    hdr_init(1, highest, 3, &grp_mt);
    hdr_init(1, highest, 3, &raw);
    hdr_init(1, highest, 3, &post);

    t = cpu_seconds();
    for (i = 0; i < n; i++) hdr_record_corrected_value(per, lat[i], INTERVAL_NS);
    row("per-request", per, cpu_seconds() - t);

    qsort(lat, n, sizeof(int64_t), cmp64);
    for (i = 0; i < n; i++)
    {
        if (ng > 0 && g[ng - 1].value == lat[i]) g[ng - 1].count++;
        else { g[ng].value = lat[i]; g[ng].count = 1; ng++; }
    }

    t = cpu_seconds();
    for (i = 0; i < ng; i++) hdr_record_corrected_values(grp, g[i].value, g[i].count, INTERVAL_NS);
    row("grouped", grp, cpu_seconds() - t);

    t = cpu_seconds();
    for (i = 0; i < 4; i++)
    {
        jobs[i].h = grp_mt; jobs[i].g = g; jobs[i].n = ng; jobs[i].part = (int)i;
        pthread_create(&th[i], NULL, mt_record, &jobs[i]);
    }
    for (i = 0; i < 4; i++) pthread_join(th[i], NULL);
    row("grouped-mt", grp_mt, cpu_seconds() - t);

    for (i = 0; i < ng; i++) hdr_record_values(raw, g[i].value, g[i].count);
    t = cpu_seconds();
    hdr_add_while_correcting_for_coordinated_omission(post, raw, INTERVAL_NS);
    row("post-hoc", post, cpu_seconds() - t);

    printf("groups=%zu requests=%zu stalls=%d interval=%dns\n", ng, n, stalls, INTERVAL_NS);

    hdr_close(per); hdr_close(grp); hdr_close(grp_mt); hdr_close(raw); hdr_close(post);
    free(lat); free(g);
    return 0;
}
