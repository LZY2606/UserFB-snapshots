/* markup-replay: feed a file to GMarkupParseContext in chunks and print every
 * callback together with the location information the context reports.
 *
 *   markup-replay [--chunk N | --random MAX --seed S] [--quiet] FILE
 *
 * --chunk 0 (default) feeds the whole file in one call.
 * --quiet prints only event counts (used for large inputs).
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static gboolean quiet = FALSE;
static unsigned long n_events = 0;

static void
loc (GMarkupParseContext *c, const char *what)
{
  int l, ch;
  g_markup_parse_context_get_position (c, &l, &ch);
  printf ("%s pos=%d:%d off=%" G_GSIZE_FORMAT, what, l, ch,
          g_markup_parse_context_get_offset (c));
}

static void
on_start (GMarkupParseContext *c, const char *name, const char **an,
          const char **av, gpointer u, GError **e)
{
  gsize tl, tc, to;
  n_events++;
  if (quiet)
    return;
  g_markup_parse_context_get_tag_start (c, &tl, &tc, &to);
  loc (c, "start");
  printf (" <%s> tag=%" G_GSIZE_FORMAT ":%" G_GSIZE_FORMAT "+%" G_GSIZE_FORMAT,
          name, tl, tc, to);
  for (unsigned i = 0; an[i]; i++)
    {
      size_t a, b, o, d, f, g;
      g_markup_parse_context_get_attribute_position (c, i, &a, &b, &o, &d, &f, &g);
      printf (" %s=\"%s\"@%zu:%zu+%zu..%zu:%zu+%zu", an[i], av[i], a, b, o, d, f, g);
    }
  printf ("\n");
}

static void
on_end (GMarkupParseContext *c, const char *name, gpointer u, GError **e)
{
  gsize tl, tc, to;
  n_events++;
  if (quiet)
    return;
  g_markup_parse_context_get_tag_start (c, &tl, &tc, &to);
  loc (c, "end");
  printf (" </%s> tag=%" G_GSIZE_FORMAT ":%" G_GSIZE_FORMAT "+%" G_GSIZE_FORMAT "\n",
          name, tl, tc, to);
}

static void
on_text (GMarkupParseContext *c, const char *t, gsize len, gpointer u, GError **e)
{
  n_events++;
  if (quiet)
    return;
  loc (c, "text");
  printf (" len=%" G_GSIZE_FORMAT "\n", len);
}

static void
on_pass (GMarkupParseContext *c, const char *t, gsize len, gpointer u, GError **e)
{
  n_events++;
  if (quiet)
    return;
  loc (c, "passthrough");
  printf (" len=%" G_GSIZE_FORMAT "\n", len);
}

static GMarkupParser parser = { on_start, on_end, on_text, on_pass, NULL };

int
main (int argc, char **argv)
{
  long chunk = 0, rmax = 0;
  unsigned seed = 1;
  const char *path = NULL;
  gchar *buf;
  gsize len;
  GError *err = NULL;
  gboolean ok = TRUE;
  GMarkupParseContext *ctx;

  for (int i = 1; i < argc; i++)
    {
      if (!strcmp (argv[i], "--chunk") && i + 1 < argc)
        chunk = atol (argv[++i]);
      else if (!strcmp (argv[i], "--random") && i + 1 < argc)
        rmax = atol (argv[++i]);
      else if (!strcmp (argv[i], "--seed") && i + 1 < argc)
        seed = (unsigned) atol (argv[++i]);
      else if (!strcmp (argv[i], "--quiet"))
        quiet = TRUE;
      else
        path = argv[i];
    }
  if (!path)
    {
      fprintf (stderr, "usage: %s [--chunk N | --random MAX --seed S] [--quiet] FILE\n", argv[0]);
      return 2;
    }
  srand (seed);
  ctx = g_markup_parse_context_new (&parser, 0, NULL, NULL);

  if (chunk <= 0 && rmax <= 0)
    {
      /* whole-buffer mode */
      if (!g_file_get_contents (path, &buf, &len, &err))
        {
          fprintf (stderr, "%s\n", err->message);
          return 2;
        }
      ok = g_markup_parse_context_parse (ctx, buf, (gssize) len, &err);
      g_free (buf);
    }
  else
    {
      /* streaming mode: read the file piece by piece */
      FILE *fp = fopen (path, "rb");
      gsize cap = (gsize) (rmax > 0 ? rmax : chunk);
      if (!fp)
        {
          perror (path);
          return 2;
        }
      buf = g_malloc (cap);
      while (ok)
        {
          gsize want = rmax > 0 ? 1 + (gsize) (rand () % rmax) : cap;
          gsize got = fread (buf, 1, want, fp);
          if (got == 0)
            break;
          ok = g_markup_parse_context_parse (ctx, buf, (gssize) got, &err);
        }
      fclose (fp);
      g_free (buf);
    }

  if (ok)
    ok = g_markup_parse_context_end_parse (ctx, &err);
  if (!ok)
    printf ("error: %s\n", err->message);
  if (quiet)
    printf ("events=%lu\n", n_events);
  g_markup_parse_context_free (ctx);
  return ok ? 0 : 1;
}
