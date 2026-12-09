/* reuse-check: feed several documents through a single context, comparing
 * whole-buffer vs byte-at-a-time traces. */
#include <glib.h>
#include <stdio.h>
#include <string.h>

static GString *t;
static void on_start (GMarkupParseContext *c, const char *n, const char **a,
                      const char **v, gpointer u, GError **e)
{ g_string_append_printf (t, "S<%s>", n); }
static void on_end (GMarkupParseContext *c, const char *n, gpointer u, GError **e)
{ g_string_append_printf (t, "E</%s>", n); }
static void on_text (GMarkupParseContext *c, const char *x, gsize l, gpointer u, GError **e)
{ g_string_append_printf (t, "T%.*s|", (int) l, x); }
static GMarkupParser P = { on_start, on_end, on_text, NULL, NULL };

static char *
run (const char *buf, gsize len, int by_byte)
{
  GMarkupParseContext *c = g_markup_parse_context_new (&P, 0, NULL, NULL);
  GError *e = NULL;
  gboolean ok = TRUE;
  t = g_string_new (NULL);
  if (!by_byte)
    ok = g_markup_parse_context_parse (c, buf, len, &e);
  else
    for (gsize i = 0; i < len && ok; i++)
      ok = g_markup_parse_context_parse (c, buf + i, 1, &e);
  if (ok) ok = g_markup_parse_context_end_parse (c, &e);
  if (!ok) { g_string_append_printf (t, "X:%s", e->message); g_error_free (e); }
  g_markup_parse_context_free (c);
  return g_string_free (t, FALSE);
}

int main (void)
{
  /* several documents concatenated into one stream/context */
  const char *docs[] = {
    "<a/>",
    "<b>x</b>",
    "<c>\n<d/>\n</c>",
    "<!-- c --><e/>",
  };
  GString *all = g_string_new (NULL);
  for (unsigned i = 0; i < G_N_ELEMENTS (docs); i++)
    g_string_append (all, docs[i]);

  char *w = run (all->str, all->len, 0);
  char *b = run (all->str, all->len, 1);
  int rc = strcmp (w, b);
  printf ("reuse whole : %s\n", w);
  printf ("reuse byte1 : %s\n", b);
  printf ("%s\n", rc == 0 ? "REUSE: identical" : "REUSE: MISMATCH");
  g_free (w); g_free (b); g_string_free (all, TRUE);
  return rc;
}
