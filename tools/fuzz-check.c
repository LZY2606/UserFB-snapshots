/* fuzz-check: feed many random byte strings through the parser and require
 * the whole-buffer trace to equal the byte-at-a-time (and random-chunk)
 * trace.  Catches chunk-sensitivity on inputs the curated tests miss.
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GString *trace;

static void on_start (GMarkupParseContext *c, const char *n, const char **an,
                      const char **av, gpointer u, GError **e)
{
  gsize a, b, o;
  g_string_append_printf (trace, "S<%s", n);
  for (unsigned i = 0; an[i]; i++)
    g_string_append_printf (trace, " %s=%s", an[i], av[i]);
  g_markup_parse_context_get_tag_start (c, &a, &b, &o);
  g_string_append_printf (trace, "@%zu:%zu:%zu>", a, b, o);
}
static void on_end (GMarkupParseContext *c, const char *n, gpointer u, GError **e)
{
  g_string_append_printf (trace, "E</%s>", n);
}
static void on_text (GMarkupParseContext *c, const char *t, gsize l, gpointer u, GError **e)
{
  g_string_append_printf (trace, "T%.*s|", (int) l, t);
}
static void on_pass (GMarkupParseContext *c, const char *t, gsize l, gpointer u, GError **e)
{
  g_string_append_printf (trace, "P%.*s|", (int) l, t);
}
static GMarkupParser P = { on_start, on_end, on_text, on_pass, NULL };

static char *
run (const gchar *buf, gsize len, int mode, unsigned seed)
{
  GMarkupParseContext *c = g_markup_parse_context_new (&P, 0, NULL, NULL);
  GError *err = NULL;
  gboolean ok = TRUE;
  gsize pos = 0;

  trace = g_string_new (NULL);
  srand (seed);

  if (mode == 0)
    ok = g_markup_parse_context_parse (c, buf, len, &err);
  else
    while (pos < len && ok)
      {
        gsize n;
        if (mode == 1)
          n = 1;
        else
          n = 1 + (gsize) (rand () % 7);
        if (n > len - pos)
          n = len - pos;
        ok = g_markup_parse_context_parse (c, buf + pos, n, &err);
        pos += n;
      }
  if (ok)
    ok = g_markup_parse_context_end_parse (c, &err);
  if (!ok)
    {
      g_string_append_printf (trace, "X[%d:%s]", err->code, err->message);
      g_error_free (err);
    }
  g_markup_parse_context_free (c);
  return g_string_free (trace, FALSE);
}

int
main (void)
{
  static const char alpha[] =
    "abcdefgh<>/=\"'&;!?-\n\r\t .:[]!CDATA0123456789#x \xef\xbb\xbf";
  const int N = 4000;
  unsigned long fails = 0;

  for (int it = 0; it < N; it++)
    {
      gchar buf[120];
      gsize len = 1 + (rand () % (sizeof buf));
      for (gsize i = 0; i < len; i++)
        buf[i] = alpha[rand () % (sizeof alpha - 1)];

      char *ref = run (buf, len, 0, 0);
      char *b1 = run (buf, len, 1, 0);
      char *br = run (buf, len, 2, (unsigned) it + 1);

      if (strcmp (ref, b1) != 0 || strcmp (ref, br) != 0)
        {
          fails++;
          if (fails <= 5)
            g_print ("FUZZ FAIL it=%d len=%zu\n  ref=%s\n  b1 =%s\n  br =%s\n",
                     it, len, ref, b1, br);
        }
      g_free (ref);
      g_free (b1);
      g_free (br);
    }

  g_print ("fuzz iterations=%d failures=%lu\n", N, fails);
  return fails ? 1 : 0;
}
