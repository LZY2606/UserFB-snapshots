/* api-smoke: exercise the non-parser public entry points to confirm their
 * behaviour is unchanged after the rewrite. */
#include <glib.h>
#include <stdio.h>
#include <string.h>

static void
check_str (const char *what, const char *got, const char *want)
{
  if (strcmp (got, want) != 0)
    {
      g_print ("FAIL %s: got '%s' want '%s'\n", what, got, want);
      exit (1);
    }
  g_print ("ok %s\n", what);
}

int
main (void)
{
  char *s;

  s = g_markup_escape_text ("a<b>&\"'c", -1);
  check_str ("escape_text", s, "a&lt;b&gt;&amp;&quot;&apos;c");
  g_free (s);

  s = g_markup_printf_escaped ("<%s>%s</%s>", "t", "x&y", "t");
  check_str ("printf_escaped", s, "<t>x&amp;y</t>");
  g_free (s);

  /* collect_attributes: string, strdup, boolean, optional, tristate */
  const char *names[] = { "name", "dup", "flag", "maybe", "opt", NULL };
  const char *vals[] = { "widget", "copy", "true", "false", "v", NULL };
  const char *sp = NULL;
  char *dp = NULL;
  const char *op = NULL;
  gboolean bp = FALSE;
  gint tri = 0;
  GError *err = NULL;
  gboolean ok = g_markup_collect_attributes (
      "w", names, vals, &err,
      G_MARKUP_COLLECT_STRING, "name", &sp,
      G_MARKUP_COLLECT_STRDUP, "dup", &dp,
      G_MARKUP_COLLECT_BOOLEAN, "flag", &bp,
      G_MARKUP_COLLECT_TRISTATE, "maybe", &tri,
      G_MARKUP_COLLECT_STRING | G_MARKUP_COLLECT_OPTIONAL, "opt", &op,
      G_MARKUP_COLLECT_INVALID);
  if (!ok || strcmp (sp, "widget") || strcmp (dp, "copy") || !bp ||
      tri != FALSE || op == NULL || strcmp (op, "v"))
    {
      g_print ("FAIL collect_attributes ok=%d\n", ok);
      if (err) g_print ("  %s\n", err->message);
      return 1;
    }
  g_free (dp);
  g_print ("ok collect_attributes\n");

  /* unknown attribute -> error (we only ask to collect "wanted") */
  const char *n2[] = { "wanted", "bogus", NULL };
  const char *v2[] = { "1", "2", NULL };
  const char *wp = NULL;
  g_clear_error (&err);
  ok = g_markup_collect_attributes ("w", n2, v2, &err,
                                    G_MARKUP_COLLECT_STRING | G_MARKUP_COLLECT_OPTIONAL,
                                    "wanted", &wp,
                                    G_MARKUP_COLLECT_INVALID);
  if (ok || err == NULL)
    {
      g_print ("FAIL collect unknown-attr not rejected\n");
      return 1;
    }
  g_clear_error (&err);
  g_print ("ok collect unknown-attr rejected\n");

  /* ref/unref of a context */
  GMarkupParser empty = { 0 };
  GMarkupParseContext *c = g_markup_parse_context_new (&empty, 0, NULL, NULL);
  g_markup_parse_context_ref (c);
  g_markup_parse_context_unref (c);
  g_markup_parse_context_unref (c);
  g_print ("ok ref/unref\n");

  g_print ("ALL API SMOKE TESTS PASSED\n");
  return 0;
}
