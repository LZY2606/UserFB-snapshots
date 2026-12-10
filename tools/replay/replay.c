/*
 * statsite-replay: feed captured statsd lines through the statsite
 * aggregation core without a network listener, and print what a flush
 * would emit.
 *
 *   statsite-replay [-e timer_eps] [-q 0.5,0.95,0.99] [-p set_precision] [file]
 *
 * Input: one statsd message per line ("name:value|type[|@rate]").
 * A line consisting of "--flush" emits the current interval and starts
 * a new one; the last interval is flushed at end of input.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include "metrics.h"

static double *QUANTS;
static int NUM_QUANTS;
static int INTERVAL;

static int emit(void *data, metric_type type, char *name, void *value) {
    FILE *out = data;
    timer_hist *t;
    switch (type) {
        case KEY_VAL:
            fprintf(out, "%d kv.%s|%f\n", INTERVAL, name, *(double*)value);
            break;
        case GAUGE:
            fprintf(out, "%d gauges.%s|%f\n", INTERVAL, name, ((gauge_t*)value)->value);
            break;
        case COUNTER:
            fprintf(out, "%d counts.%s|%f\n", INTERVAL, name, counter_sum(value));
            break;
        case SET:
            fprintf(out, "%d sets.%s|%llu\n", INTERVAL, name, (unsigned long long)set_size(value));
            break;
        case TIMER:
            t = value;
            fprintf(out, "%d timers.%s.sum|%f\n", INTERVAL, name, timer_sum(&t->tm));
            fprintf(out, "%d timers.%s.mean|%f\n", INTERVAL, name, timer_mean(&t->tm));
            fprintf(out, "%d timers.%s.lower|%f\n", INTERVAL, name, timer_min(&t->tm));
            fprintf(out, "%d timers.%s.upper|%f\n", INTERVAL, name, timer_max(&t->tm));
            fprintf(out, "%d timers.%s.count|%llu\n", INTERVAL, name, (unsigned long long)timer_count(&t->tm));
            fprintf(out, "%d timers.%s.stdev|%f\n", INTERVAL, name, timer_stddev(&t->tm));
            for (int i = 0; i < NUM_QUANTS; i++) {
                fprintf(out, "%d timers.%s.p%g|%f\n", INTERVAL, name, QUANTS[i] * 100,
                        timer_query(&t->tm, QUANTS[i]));
            }
            break;
        default:
            break;
    }
    return 0;
}

static void flush(metrics *m) {
    metrics_iter(m, stdout, emit);
    destroy_metrics(m);
    INTERVAL++;
}

static int parse_line(metrics *m, char *line) {
    char *colon = strchr(line, ':');
    if (!colon) return -1;
    *colon = '\0';
    char *val = colon + 1;
    char *bar = strchr(val, '|');
    if (!bar) return -1;
    *bar = '\0';
    char *type = bar + 1;
    double rate = 1.0;
    char *bar2 = strchr(type, '|');
    if (bar2) {
        *bar2 = '\0';
        if (bar2[1] == '@') {
            double r = strtod(bar2 + 2, NULL);
            if (r > 0 && r <= 1) rate = r;
        }
    }
    if (!strcmp(type, "s")) return metrics_set_update(m, line, val);

    char *end;
    double v = strtod(val, &end);
    if (end == val) return -1;
    if (!strcmp(type, "ms") || !strcmp(type, "h"))
        return metrics_add_sample(m, TIMER, line, v, rate);
    if (!strcmp(type, "c"))
        return metrics_add_sample(m, COUNTER, line, v / rate, rate);
    if (!strcmp(type, "g"))
        return metrics_add_sample(m, (val[0] == '+' || val[0] == '-') ? GAUGE_DELTA : GAUGE, line, v, 1.0);
    if (!strcmp(type, "kv"))
        return metrics_add_sample(m, KEY_VAL, line, v, 1.0);
    return -1;
}

int main(int argc, char **argv) {
    double eps = 0.01;
    double default_q[] = {0.5, 0.95, 0.99};
    unsigned char precision = 12;
    QUANTS = default_q;
    NUM_QUANTS = 3;
    const char *path = NULL;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-e") && i + 1 < argc) {
            eps = strtod(argv[++i], NULL);
        } else if (!strcmp(argv[i], "-p") && i + 1 < argc) {
            precision = (unsigned char)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "-q") && i + 1 < argc) {
            char *list = strdup(argv[++i]);
            QUANTS = malloc(32 * sizeof(double));
            NUM_QUANTS = 0;
            for (char *tok = strtok(list, ","); tok && NUM_QUANTS < 32; tok = strtok(NULL, ","))
                QUANTS[NUM_QUANTS++] = strtod(tok, NULL);
        } else {
            path = argv[i];
        }
    }

    FILE *in = path ? fopen(path, "r") : stdin;
    if (!in) { perror(path); return 1; }

    metrics m;
    if (init_metrics(eps, QUANTS, NUM_QUANTS, NULL, precision, &m)) return 1;

    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    long lines = 0, bad = 0;
    while ((len = getline(&line, &cap, in)) > 0) {
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (!len) continue;
        if (!strcmp(line, "--flush")) {
            flush(&m);
            init_metrics(eps, QUANTS, NUM_QUANTS, NULL, precision, &m);
            continue;
        }
        lines++;
        if (parse_line(&m, line)) bad++;
    }
    flush(&m);
    free(line);

    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    fprintf(stderr, "replayed %ld lines (%ld rejected), cpu %.1f ms\n", lines, bad,
            ru.ru_utime.tv_sec * 1e3 + ru.ru_utime.tv_usec / 1e3);
    return 0;
}
