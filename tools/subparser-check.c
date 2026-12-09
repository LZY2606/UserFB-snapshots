/* subparser-check: verify g_markup_parse_context_push/pop behavior and the
 * IGNORE_QUALIFIED flag produce identical traces across every chunking.
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GString *trace;

static void
rec (GMarkupParseContext *c, const char *what, const char *name)
{
  int l, ch;
  g_markup_parse_context_get_position (c, &l, &ch);
  g_string_append_printf (trace, "%s %s pos=%d:%d off=%" G_GSIZE_FORMAT "\n",
                          what, name ? name : "", l, ch,
                          g_markup_parse_context_get_offset (c));
}

/* The subparser and outer parser. */
static void sub_start (GMarkupParseContext *, const char *, const char **,
                       const char **, gpointer, GError **);
static void sub_end (GMarkupParseContext *, const char *, gpointer, GError **);
static void outer_end (GMarkupParseContext *, const char *, gpointer, GError **);
static void outer_start2 (GMarkupParseContext *, const char *, const char **,
                          const char **, gpointer, GError **);

static GMarkupParser sub_parser = {
  sub_start, sub_end, NULL, NULL, NULL
};

static void
sub_start (GMarkupParseContext *c, const char *n, const char **an,
           const char **av, gpointer u, GError **e)
{
  g_string_append_printf (trace, "  SUB-START %s user=%s\n", n,
                          (char *) g_markup_parse_context_get_user_data (c));
}

static void
sub_end (GMarkupParseContext *c, const char *n, gpointer u, GError **e)
{
  g_string_append_printf (trace, "  SUB-END %s\n", n);
}

static void
outer_start2 (GMarkupParseContext *c, const char *n, const char **an,
              const char **av, gpointer u, GError **e)
{
  rec (c, "OUTER-START", n);
  if (strcmp (n, "wrap") == 0)
    g_markup_parse_context_push (c, &sub_parser, (gpointer) "sub-data");
}

static void
outer_end (GMarkupParseContext *c, const char *n, gpointer u, GError **e)
{
  rec (c, "OUTER-END", n);
  if (strcmp (n, "wrap") == 0)
    {
      gpointer ud = g_markup_parse_context_pop (c);
      g_string_append_printf (trace, "  POP user=%s\n", (char *) ud);
    }
}

static GMarkupParser outer_parser = { outer_start2, outer_end, NULL, NULL, NULL };

static char *
run (const char *buf, gsize len, int chunk, GMarkupParseFlags flags)
{
  GMarkupParseContext *c =
      g_markup_parse_context_new (&outer_parser, flags, (gpointer) "outer", NULL);
  GError *err = NULL;
  gboolean ok = TRUE;
  gsize pos = 0;

  trace = g_string_new (NULL);

  if (chunk == 0)
    ok = g_markup_parse_context_parse (c, buf, len, &err);
  else
    while (pos < len && ok)
      {
        gsize n = len - pos;
        if (n > (gsize) chunk)
          n = chunk;
        ok = g_markup_parse_context_parse (c, buf + pos, n, &err);
        pos += n;
      }
  if (ok)
    ok = g_markup_parse_context_end_parse (c, &err);
  if (!ok)
    {
      g_string_append_printf (trace, "ERROR: %s\n", err->message);
      g_error_free (err);
    }
  g_markup_parse_context_free (c);
  return g_string_free (trace, FALSE);
}

int
main (void)
{
  const char *docs[] = {
    "<root><wrap><a/><b>x</b></wrap><wrap/></root>",
    "<r><wrap>\n<nested a='1'/>\n</wrap></r>",
    /* qualified content ignored via flag */
    "<r><ns:a xmlns:ns='u'><ns:b/></ns:a><c/></r>",
  };
  GMarkupParseFlags flags[] = { 0, G_MARKUP_IGNORE_QUALIFIED };
  unsigned long fails = 0, checks = 0;

  for (unsigned f = 0; f < G_N_ELEMENTS (flags); f++)
    for (unsigned d = 0; d < G_N_ELEMENTS (docs); d++)
      {
        gsize len = strlen (docs[d]);
        char *ref = run (docs[d], len, 0, flags[f]);
        for (int k = 1; k <= (int) len; k++)
          {
            char *got = run (docs[d], len, k, flags[f]);
            checks++;
            if (strcmp (ref, got) != 0)
              {
                fails++;
                g_print ("FAIL flags=%u doc=%u chunk=%d\n--- ref ---\n%s\n"
                         "--- got ---\n%s\n", flags[f], d, k, ref, got);
                g_free (got);
                break;
              }
            g_free (got);
          }
        g_free (ref);
      }

  g_print ("subparser checks=%lu failures=%lu\n", checks, fails);
  return fails ? 1 : 0;
}
