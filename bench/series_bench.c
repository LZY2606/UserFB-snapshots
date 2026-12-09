/*
 * series_bench: replays a metrics-index workload against libart.
 *
 * Keys are Prometheus-style series names (metric{label="value",...}).
 * Phases:
 *   load    - insert every live series once
 *   ingest  - scrape rounds (upsert every series of a deployment), pod
 *             restarts (delete a pod's series, insert the replacement's),
 *             per-pod prefix queries and a few point lookups
 *   lookup  - dashboard pass: exact lookups of every live series plus one
 *             per-pod prefix query, in scrape order
 *
 * usage: series_bench [seed] [deployments] [pods_per_deployment] [events] [lookup_rounds]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "art.h"

/* ---------- helpers ---------- */
static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27; return rs * 2685821657736338717ULL; }
static uint64_t H;
static void mix(uint64_t v) { H ^= v; H *= 1099511628211ULL; H ^= H >> 29; }
static double cpu(void) { return (double)clock() / CLOCKS_PER_SEC; }

typedef struct { char **v; int n, cap; } strv;
static void push(strv *s, const char *x) {
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 1024; s->v = realloc(s->v, s->cap * sizeof(char *)); }
    s->v[s->n++] = strdup(x);
}

/* ---------- metrics series workload ---------- */
static const char *ALPH = "bcdfghjklmnpqrstvwxz2456789";
static void hstr(char *o, int n) { for (int i = 0; i < n; i++) o[i] = ALPH[rnd() % 27]; o[n] = 0; }
static const char *CL[] = {"prod-eu-west-1", "prod-eu-west-2", "prod-us-east-1", "staging-eu-west-1"};
static const char *APPS[] = {"payments", "ledger", "checkout", "search", "identity", "notifications", "billing", "catalog"};
static const char *KIND[] = {"gateway", "worker", "api"};
static const char *METH[] = {"GET", "POST", "PUT", "DELETE", "PATCH", "HEAD"};
static const char *ST[] = {"200", "201", "204", "301", "400", "404", "409", "500", "503"};
static const char *LE[] = {"0.005", "0.01", "0.025", "0.05", "0.1", "0.25", "0.5", "1", "2.5", "5", "10", "+Inf"};
static const char *GM[] = {"GetOrder", "ListOrders", "CreateOrder", "UpdateOrder", "DeleteOrder", "WatchOrders", "BatchGet", "Health"};
static const char *MET[] = {"http_server_requests_seconds_bucket", "http_server_requests_seconds_count", "grpc_server_handled_total",
                            "container_cpu_usage_seconds_total", "container_memory_working_set_bytes", "kafka_consumer_fetch_manager_records_lag"};

typedef struct { const char *cl; char ns[48]; char dep[64]; const char *app; } deploy;

static void pod_series(const deploy *d, const char *pod, strv *out) {
    char base[256], buf[512];
    snprintf(base, sizeof base, "cluster=\"%s\",namespace=\"%s\",pod=\"%s\",container=\"%s-server\"", d->cl, d->ns, pod, d->app);
    for (int m = 0; m < 6; m++) {
        if (m == 0) {
            for (int a = 0; a < 6; a++) for (int b = 0; b < 9; b++) for (int c = 0; c < 12; c++) {
                snprintf(buf, sizeof buf, "%s{%s,method=\"%s\",status=\"%s\",le=\"%s\"}", MET[m], base, METH[a], ST[b], LE[c]); push(out, buf); }
        } else if (m == 1) {
            for (int a = 0; a < 6; a++) for (int b = 0; b < 9; b++) {
                snprintf(buf, sizeof buf, "%s{%s,method=\"%s\",status=\"%s\"}", MET[m], base, METH[a], ST[b]); push(out, buf); }
        } else if (m == 2) {
            for (int a = 0; a < 8; a++) for (int b = 0; b < 2; b++) {
                snprintf(buf, sizeof buf, "%s{%s,grpc_method=\"%s\",grpc_code=\"%s\"}", MET[m], base, GM[a], b ? "Unavailable" : "OK"); push(out, buf); }
        } else if (m == 5) {
            int np = 2 + (int)(rnd() % 5);
            for (int p = 0; p < np; p++) {
                snprintf(buf, sizeof buf, "%s{%s,topic=\"%s.events.v1\",partition=\"%d\"}", MET[m], base, d->ns, p); push(out, buf); }
        } else {
            snprintf(buf, sizeof buf, "%s{%s}", MET[m], base); push(out, buf);
        }
    }
}

static void free_strv(strv *s) { for (int i = 0; i < s->n; i++) free(s->v[i]); free(s->v); s->v = NULL; s->n = s->cap = 0; }

static const char *pfx;
static long viol, stale_q, n_up, n_ins, n_del, n_look;
static int cb_count(void *d, const unsigned char *k, uint32_t l, void *v) {
    if (strncmp((const char *)k, pfx, strlen(pfx))) viol++;
    (*(long *)d)++; mix(l); mix((uintptr_t)v); mix(k[l / 2]); return 0;
}

static void perf(uint64_t seed, int ND, int PPD, int EV, int LR, double out[3]) {
    rs = seed * 0x9E3779B97F4A7C15ULL + 1; H = 1469598103934665603ULL;
    deploy *D = calloc(ND, sizeof(deploy));
    char tmp[32];
    for (int i = 0; i < ND; i++) {
        D[i].cl = CL[rnd() % 4]; D[i].app = APPS[rnd() % 8];
        snprintf(D[i].ns, sizeof D[i].ns, "%s-%s", D[i].app, KIND[rnd() % 3]);
        hstr(tmp, 9); snprintf(D[i].dep, sizeof D[i].dep, "%s-%s", D[i].ns, tmp);
    }
    char (*pods)[96] = calloc((size_t)ND * PPD, 96);
    strv *ser = calloc((size_t)ND * PPD, sizeof(strv));
    for (int i = 0; i < ND * PPD; i++) { hstr(tmp, 5); snprintf(pods[i], 96, "%s-%s", D[i / PPD].dep, tmp); pod_series(&D[i / PPD], pods[i], &ser[i]); }
    /* pre-generate event script so generation cost is outside timing */
    int *ev = malloc(sizeof(int) * EV * 2);
    strv *nser = calloc(EV, sizeof(strv));
    char (*npod)[96] = calloc(EV, 96);
    for (int e = 0; e < EV; e++) {
        uint64_t x = rnd() % 100; int i = (int)(rnd() % ND);
        if (x < 86) { ev[2 * e] = 0; ev[2 * e + 1] = i; }
        else if (x < 93) { ev[2 * e] = 1; ev[2 * e + 1] = i * PPD + (int)(rnd() % PPD); hstr(tmp, 5); snprintf(npod[e], 96, "%s-%s", D[i].dep, tmp); pod_series(&D[i], npod[e], &nser[e]); }
        else if (x < 97) { ev[2 * e] = 2; ev[2 * e + 1] = i * PPD + (int)(rnd() % PPD); }
        else { ev[2 * e] = 3; ev[2 * e + 1] = i * PPD + (int)(rnd() % PPD); }
    }
    art_tree t; art_tree_init(&t);
    uintptr_t val = 1; char pq[512]; long cnt;
    double c0 = cpu();
    for (int i = 0; i < ND * PPD; i++) for (int j = 0; j < ser[i].n; j++) {
        const char *k = ser[i].v[j]; mix((uintptr_t)art_insert_no_replace(&t, (const unsigned char *)k, (int)strlen(k) + 1, (void *)val++)); }
    double c1 = cpu();
    for (int e = 0; e < EV; e++) {
        int ty = ev[2 * e], a = ev[2 * e + 1];
        if (ty == 0) {
            for (int p = a * PPD; p < (a + 1) * PPD; p++) for (int j = 0; j < ser[p].n; j++) {
                const char *k = ser[p].v[j]; mix((uintptr_t)art_insert(&t, (const unsigned char *)k, (int)strlen(k) + 1, (void *)val++)); n_up++; }
        } else if (ty == 1) {
            char oldpod[96]; memcpy(oldpod, pods[a], 96);
            for (int j = 0; j < ser[a].n; j++) { const char *k = ser[a].v[j]; mix((uintptr_t)art_delete(&t, (const unsigned char *)k, (int)strlen(k) + 1)); n_del++; }
            strv sw = ser[a]; ser[a] = nser[e]; nser[e] = sw; memcpy(pods[a], npod[e], 96);
            for (int j = 0; j < ser[a].n; j++) { const char *k = ser[a].v[j]; mix((uintptr_t)art_insert_no_replace(&t, (const unsigned char *)k, (int)strlen(k) + 1, (void *)val++)); n_ins++; }
            /* dashboard panels typed by hand: the pod name with one character of the
             * replica-set hash wrong, and the pod that was just replaced */
            const deploy *d = &D[a / PPD];
            char typo[96]; memcpy(typo, pods[a], 96);
            size_t hp = strlen(d->ns) + 1 + (size_t)(rnd() % 9);
            typo[hp] = typo[hp] == 'z' ? 'x' : 'z';
            for (int q = 0; q < 6; q++) {
                snprintf(pq, sizeof pq, "%s{cluster=\"%s\",namespace=\"%s\",pod=\"%s\",container=\"%s-server\",method=\"%s\"", MET[q % 2], d->cl, d->ns, (q & 1) ? oldpod : typo, d->app, METH[q]);
                cnt = 0; pfx = pq; art_iter_prefix(&t, (const unsigned char *)pq, (int)strlen(pq), cb_count, &cnt); mix(cnt); stale_q++;
            }
        } else if (ty == 2) {
            const deploy *d = &D[a / PPD];
            snprintf(pq, sizeof pq, "%s{cluster=\"%s\",namespace=\"%s\",pod=\"%s\"", MET[rnd() % 6], d->cl, d->ns, pods[a]);
            cnt = 0; pfx = pq; art_iter_prefix(&t, (const unsigned char *)pq, (int)strlen(pq), cb_count, &cnt); mix(cnt);
        } else {
            for (int j = 0; j < ser[a].n && j < 8; j++) { const char *k = ser[a].v[j]; mix((uintptr_t)art_search(&t, (const unsigned char *)k, (int)strlen(k) + 1)); n_look++; }
        }
    }
    double c2 = cpu();
    for (int r = 0; r < LR; r++) {
        for (int p = 0; p < ND * PPD; p++) {
            for (int j = 0; j < ser[p].n; j++) { const char *k = ser[p].v[j]; mix((uintptr_t)art_search(&t, (const unsigned char *)k, (int)strlen(k) + 1)); n_look++; }
            const deploy *d = &D[p / PPD];
            int mm = (p + r) % 6;
            if (mm < 2) snprintf(pq, sizeof pq, "%s{cluster=\"%s\",namespace=\"%s\",pod=\"%s\",container=\"%s-server\",method=\"%s\",status=\"%s\"", MET[mm], d->cl, d->ns, pods[p], d->app, METH[(p + r) % 6], ST[(p * 7 + r) % 9]);
            else snprintf(pq, sizeof pq, "%s{cluster=\"%s\",namespace=\"%s\",pod=\"%s\"", MET[mm], d->cl, d->ns, pods[p]);
            cnt = 0; pfx = pq; art_iter_prefix(&t, (const unsigned char *)pq, (int)strlen(pq), cb_count, &cnt); mix(cnt);
        }
    }
    double c3 = cpu();
    mix(art_size(&t));
    art_tree_destroy(&t);
    out[0] = c1 - c0; out[1] = c2 - c1; out[2] = c3 - c2;
    for (int i = 0; i < ND * PPD; i++) free_strv(&ser[i]);
    for (int e = 0; e < EV; e++) free_strv(&nser[e]);
    free(ser); free(nser); free(npod); free(pods); free(ev); free(D);
}

int main(int argc, char **argv) {
    uint64_t s = argc > 1 ? strtoull(argv[1], 0, 10) : 2024;
    int ND = argc > 2 ? atoi(argv[2]) : 50, PPD = argc > 3 ? atoi(argv[3]) : 8;
    int EV = argc > 4 ? atoi(argv[4]) : 250, LR = argc > 5 ? atoi(argv[5]) : 3;
    double o[3];
    perf(s, ND, PPD, EV, LR, o);
    printf("series bench: seed=%llu deployments=%d pods/deployment=%d events=%d\n", (unsigned long long)s, ND, PPD, EV);
    printf("  load    %8.1f ms\n", o[0] * 1e3);
    printf("  ingest  %8.1f ms  (%ld upserts, %ld inserts, %ld deletes)\n", o[1] * 1e3, n_up, n_ins, n_del);
    printf("  lookup  %8.1f ms  (%ld exact lookups)\n", o[2] * 1e3, n_look);
    printf("  hand-typed pod queries: %ld, results outside the requested prefix: %ld\n", stale_q, viol);
    printf("  result digest %016llx\n", (unsigned long long)H);
    return 0;
}
