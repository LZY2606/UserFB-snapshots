/* mem-rss: stream a file through GMarkupParseContext in fixed-size chunks and
 * report peak resident set size via getrusage() and event counts.
 *
 *   mem-rss [--chunk N] [--max-bytes B] FILE
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

static unsigned long n_events = 0;

static void
on_start (GMarkupParseContext *c, const char *name, const char **an,
          const char **av, gpointer u, GError **e)
{
  n_events++;
}

static void
on_end (GMarkupParseContext *c, const char *name, gpointer u, GError **e)
{
  n_events++;
}

static void
on_text (GMarkupParseContext *c, const char *t, gsize len, gpointer u,
         GError **e)
{
  n_events++;
}

static void
on_pass (GMarkupParseContext *c, const char *t, gsize len, gpointer u,
         GError **e)
{
  n_events++;
}

static GMarkupParser parser = { on_start, on_end, on_text, on_pass, NULL };

static long
peak_rss_bytes (void)
{
  struct rusage ru;
  getrusage (RUSAGE_SELF, &ru);
#ifdef __APPLE__
  return ru.ru_maxrss; /* bytes on macOS */
#else
  return ru.ru_maxrss * 1024L; /* kilobytes on Linux */
#endif
}

int
main (int argc, char **argv)
{
  long chunk = 65536;
  long max_bytes = -1;
  const char *path = NULL;
  GError *err = NULL;

  for (int i = 1; i < argc; i++)
    {
      if (!strcmp (argv[i], "--chunk") && i + 1 < argc)
        chunk = atol (argv[++i]);
      else if (!strcmp (argv[i], "--max-bytes") && i + 1 < argc)
        max_bytes = atol (argv[++i]);
      else
        path = argv[i];
    }
  if (!path || chunk <= 0)
    {
      fprintf (stderr, "usage: %s [--chunk N] [--max-bytes B] FILE\n",
               argv[0]);
      return 2;
    }

  FILE *fp = fopen (path, "rb");
  if (!fp)
    {
      perror (path);
      return 2;
    }

  GMarkupParseContext *ctx =
      g_markup_parse_context_new (&parser, 0, NULL, NULL);
  gchar *buf = g_malloc ((gsize) chunk);
  gboolean ok = TRUE;
  long total = 0;

  while (ok)
    {
      gsize got = fread (buf, 1, (gsize) chunk, fp);
      if (got == 0)
        break;
      total += (long) got;
      ok = g_markup_parse_context_parse (ctx, buf, (gssize) got, &err);
      if (max_bytes > 0 && total >= max_bytes)
        break;
    }
  if (ok)
    ok = g_markup_parse_context_end_parse (ctx, &err);
  if (!ok)
    fprintf (stderr, "parse error: %s\n", err->message);

  long rss = peak_rss_bytes ();
  printf ("bytes=%ld events=%lu peak_rss=%.2f MiB (%ld bytes) ok=%d\n",
          total, n_events, rss / (1024.0 * 1024.0), rss, ok);

  g_free (buf);
  g_markup_parse_context_free (ctx);
  fclose (fp);
  return ok ? 0 : 1;
}
