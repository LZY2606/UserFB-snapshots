/**
 * statsd-replay: feed recorded statsd datagrams to the statsd plugin offline.
 *
 * Reads statsd lines from stdin (or a file). A line consisting of "#flush"
 * triggers one read interval, exactly like the daemon's read callback. A final
 * flush happens at end of input. Every value the plugin dispatches is printed
 * as
 *
 *   <interval> <type> <type_instance> <value>
 *
 * Options:
 *   -p <percent>   add a TimerPercentile (may be repeated)
 *   -l -u -s -c    enable TimerLower / TimerUpper / TimerSum / TimerCount
 *   -C             enable CounterSum
 *   -m             also print heap bytes in use after every interval
 *
 * Licensed under the same terms as collectd (MIT).
 **/

#include "../../src/statsd.c"

#include <stdarg.h>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

static unsigned long replay_interval;

/* ---- minimal daemon surface used by the plugin ---- */

int plugin_dispatch_values(value_list_t const *vl) {
  double v;
  if (strcmp(vl->type, "derive") == 0)
    v = (double)vl->values[0].derive;
  else
    v = vl->values[0].gauge;
  printf("%lu %s %s %.9g\n", replay_interval, vl->type, vl->type_instance, v);
  return 0;
}

void plugin_log(int level, char const *format, ...) {
  if (level > LOG_WARNING)
    return;
  va_list ap;
  va_start(ap, format);
  fputs("log: ", stderr);
  vfprintf(stderr, format, ap);
  fputc('\n', stderr);
  va_end(ap);
}

void daemon_log(int level, char const *format, ...) {
  if (level > LOG_WARNING)
    return;
  va_list ap;
  va_start(ap, format);
  vfprintf(stderr, format, ap);
  fputc('\n', stderr);
  va_end(ap);
}

int plugin_register_complex_config(const char *t, int (*cb)(oconfig_item_t *)) {
  return 0;
}
int plugin_register_init(const char *n, plugin_init_cb cb) { return 0; }
int plugin_register_read(const char *n, int (*cb)(void)) { return 0; }
int plugin_register_shutdown(const char *n, int (*cb)(void)) { return 0; }
int cf_util_get_boolean(const oconfig_item_t *ci, bool *ret) { return EINVAL; }
int cf_util_get_double(const oconfig_item_t *ci, double *ret) { return EINVAL; }
int cf_util_get_string(const oconfig_item_t *ci, char **ret) { return EINVAL; }
int cf_util_get_service(const oconfig_item_t *ci, char **ret) { return EINVAL; }
int uc_get_rate(const data_set_t *ds, const value_list_t *vl, gauge_t **r) {
  return ENOTSUP;
}
const data_set_t *plugin_get_ds(const char *name) { return NULL; }
cdtime_t plugin_get_interval(void) { return TIME_T_TO_CDTIME_T(10); }

static size_t heap_in_use(void) {
#if defined(__APPLE__)
  malloc_statistics_t st;
  malloc_zone_statistics(NULL, &st);
  return st.size_in_use;
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || __GLIBC_MINOR__ >= 33)
  struct mallinfo2 mi = mallinfo2();
  return mi.uordblks;
#else
  return 0;
#endif
}

static void add_percentile(double p) {
  double *tmp = realloc(conf_timer_percentile,
                        sizeof(*tmp) * (conf_timer_percentile_num + 1));
  if (tmp == NULL)
    exit(2);
  conf_timer_percentile = tmp;
  conf_timer_percentile[conf_timer_percentile_num++] = p;
}

int main(int argc, char **argv) {
  bool show_heap = false;
  int opt;

  while ((opt = getopt(argc, argv, "p:luscCm")) != -1) {
    switch (opt) {
    case 'p':
      add_percentile(atof(optarg));
      break;
    case 'l':
      conf_timer_lower = true;
      break;
    case 'u':
      conf_timer_upper = true;
      break;
    case 's':
      conf_timer_sum = true;
      break;
    case 'c':
      conf_timer_count = true;
      break;
    case 'C':
      conf_counter_sum = true;
      break;
    case 'm':
      show_heap = true;
      break;
    default:
      fprintf(stderr, "usage: %s [-p pct]... [-l] [-u] [-s] [-c] [-C] [-m] "
                      "[trace]\n", argv[0]);
      return 2;
    }
  }

  /* static stdio buffer, so that it does not show up in the heap numbers */
  static char outbuf[1 << 16];
  setvbuf(stdout, outbuf, _IOFBF, sizeof(outbuf));

  FILE *in = stdin;
  if (optind < argc) {
    in = fopen(argv[optind], "r");
    if (in == NULL) {
      perror(argv[optind]);
      return 2;
    }
  }

  metrics_tree = c_avl_create((int (*)(const void *, const void *))strcmp);
  if (metrics_tree == NULL)
    return 2;

  char line[1024];
  while (fgets(line, sizeof(line), in) != NULL) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
      line[--len] = 0;
    if (strcmp(line, "#flush") == 0) {
      statsd_read();
      if (show_heap)
        printf("%lu heap - %zu\n", replay_interval, heap_in_use());
      replay_interval++;
      continue;
    }
    if (len == 0 || line[0] == '#')
      continue;
    statsd_parse_buffer(line);
  }
  if (show_heap)
    printf("%lu heap - %zu\n", replay_interval, heap_in_use());
  statsd_read();
  statsd_shutdown();
  return 0;
}
