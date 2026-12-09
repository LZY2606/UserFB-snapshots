/* oracle-dump: canonical trace of one file under given flags.
 * Built twice (against the original and the rewritten parser) and the two
 * outputs compared byte-for-byte.
 *
 *   oracle-dump FLAGS FILE [CHUNK]
 *
 * CHUNK 0 (or omitted) feeds the whole buffer at once; any other value feeds
 * the file in fixed-size pieces (CHUNK 1 = one byte at a time).
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void
on_start (GMarkupParseContext *c, const char *n, const char **an,
          const char **av, gpointer u, GError **e)
{
  gsize tl, tc, to;
  g_markup_parse_context_get_tag_start (c, &tl, &tc, &to);
  printf ("START %s tag=%zu:%zu+%zu\n", n, tl, tc, to);
  for (unsigned i = 0; an[i]; i++)
    {
      size_t a, b, o, d, f, g;
      g_markup_parse_context_get_attribute_position (c, i, &a, &b, &o, &d, &f, &g);
      printf ("ATTR %s=%s @%zu:%zu+%zu..%zu:%zu+%zu\n", an[i], av[i],
              a, b, o, d, f, g);
    }
}
static void on_end (GMarkupParseContext *c, const char *n, gpointer u, GError **e)
{
  gsize tl, tc, to;
  g_markup_parse_context_get_tag_start (c, &tl, &tc, &to);
  printf ("END %s tag=%zu:%zu+%zu\n", n, tl, tc, to);
}
static void on_text (GMarkupParseContext *c, const char *t, gsize l, gpointer u, GError **e)
{
  int ln, ch;
  g_markup_parse_context_get_position (c, &ln, &ch);
  printf ("TEXT len=%zu pos=%d:%d\n", l, ln, ch);
}
static void on_pass (GMarkupParseContext *c, const char *t, gsize l, gpointer u, GError **e)
{
  int ln, ch;
  g_markup_parse_context_get_position (c, &ln, &ch);
  printf ("PASS len=%zu pos=%d:%d\n", l, ln, ch);
}
static GMarkupParser P = { on_start, on_end, on_text, on_pass, NULL };

int
main (int argc, char **argv)
{
  GMarkupParseFlags flags = (GMarkupParseFlags) strtoul (argv[1], NULL, 0);
  long chunk = argc > 3 ? strtol (argv[3], NULL, 10) : 0;
  gchar *buf;
  gsize len;
  GError *err = NULL;

  if (!g_file_get_contents (argv[2], &buf, &len, &err))
    {
      fprintf (stderr, "%s\n", err->message);
      return 2;
    }

  GMarkupParseContext *c = g_markup_parse_context_new (&P, flags, NULL, NULL);
  gboolean ok = TRUE;

  if (chunk <= 0)
    {
      ok = g_markup_parse_context_parse (c, buf, len, &err);
    }
  else
    {
      gsize pos = 0;
      while (pos < len && ok)
        {
          gsize n = len - pos;
          if (n > (gsize) chunk)
            n = (gsize) chunk;
          ok = g_markup_parse_context_parse (c, buf + pos, n, &err);
          pos += n;
        }
    }
  if (ok)
    ok = g_markup_parse_context_end_parse (c, &err);
  if (!ok)
    printf ("ERROR code=%d msg=%s\n", err->code, err->message);
  else
    printf ("OK\n");
  g_markup_parse_context_free (c);
  g_free (buf);
  return 0;
}
