/* stream-check: exhaustively verify that g_markup_parse_context_parse()
 * produces an identical event/position/error trace no matter how the input
 * is split into feed() calls, and that the whole-buffer trace is the
 * reference.  Links the in-tree gmarkup.c.
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GString *trace;
static unsigned long n_cb;

static void
rec_pos (GMarkupParseContext *c, const char *tag)
{
  int l, ch;
  g_markup_parse_context_get_position (c, &l, &ch);
  g_string_append_printf (trace, "    %s pos=%d:%d off=%" G_GSIZE_FORMAT "\n",
                          tag, l, ch, g_markup_parse_context_get_offset (c));
}

static void
on_start (GMarkupParseContext *c, const char *name, const char **an,
          const char **av, gpointer u, GError **e)
{
  gsize tl, tc, to;
  n_cb++;
  g_string_append_printf (trace, "  START <%s>\n", name);
  g_markup_parse_context_get_tag_start (c, &tl, &tc, &to);
  g_string_append_printf (trace, "    tag=%" G_GSIZE_FORMAT ":%" G_GSIZE_FORMAT
                          ":%" G_GSIZE_FORMAT "\n", tl, tc, to);
  for (unsigned i = 0; an[i]; i++)
    {
      size_t a, b, o, d, f, g;
      g_markup_parse_context_get_attribute_position (c, i, &a, &b, &o, &d, &f, &g);
      g_string_append_printf (trace,
                              "    ATTR %s=\"%s\" @%zu:%zu:%zu..%zu:%zu:%zu\n",
                              an[i], av[i], a, b, o, d, f, g);
    }
  rec_pos (c, "at-callback");
}

static void
on_end (GMarkupParseContext *c, const char *name, gpointer u, GError **e)
{
  gsize tl, tc, to;
  n_cb++;
  g_string_append_printf (trace, "  END </%s>\n", name);
  g_markup_parse_context_get_tag_start (c, &tl, &tc, &to);
  g_string_append_printf (trace, "    tag=%" G_GSIZE_FORMAT ":%" G_GSIZE_FORMAT
                          ":%" G_GSIZE_FORMAT "\n", tl, tc, to);
  rec_pos (c, "at-callback");
}

static void
on_text (GMarkupParseContext *c, const char *t, gsize len, gpointer u,
         GError **e)
{
  n_cb++;
  g_string_append_printf (trace, "  TEXT[%.*s] len=%" G_GSIZE_FORMAT "\n",
                          (int) len, t, len);
  rec_pos (c, "at-callback");
}

static void
on_pass (GMarkupParseContext *c, const char *t, gsize len, gpointer u,
         GError **e)
{
  n_cb++;
  g_string_append_printf (trace, "  PASS[%.*s] len=%" G_GSIZE_FORMAT "\n",
                          (int) len, t, len);
  rec_pos (c, "at-callback");
}

static GMarkupParser parser = { on_start, on_end, on_text, on_pass, NULL };

/* Run one feeding strategy and return the full trace as a newly-allocated
 * string.  strategy controls how the buffer is divided.
 */
static char *
run_once (const gchar *buf, gsize len, GMarkupParseFlags flags,
          int fixed_chunk, int split_at, unsigned seed)
{
  GMarkupParseContext *c = g_markup_parse_context_new (&parser, flags, NULL, NULL);
  GError *err = NULL;
  gboolean ok = TRUE;
  gsize pos = 0;

  trace = g_string_new (NULL);
  n_cb = 0;
  srand (seed);

  if (split_at >= 0)
    {
      /* two feeds: [0,split_at) then [split_at,len) */
      if (split_at > 0)
        ok = g_markup_parse_context_parse (c, buf, split_at, &err);
      if (ok && len - split_at > 0)
        ok = g_markup_parse_context_parse (c, buf + split_at,
                                           len - split_at, &err);
    }
  else if (fixed_chunk == 0)
    {
      /* whole-buffer reference: a single feed */
      ok = g_markup_parse_context_parse (c, buf, len, &err);
    }
  else if (fixed_chunk > 0)
    {
      while (pos < len && ok)
        {
          gsize n = len - pos;
          if (n > (gsize) fixed_chunk)
            n = fixed_chunk;
          ok = g_markup_parse_context_parse (c, buf + pos, n, &err);
          pos += n;
        }
    }
  else
    {
      /* random chunks */
      gsize maxc = len == 0 ? 1 : (len < 9 ? len : 9);
      while (pos < len && ok)
        {
          gsize n = 1 + (gsize) (rand () % maxc);
          if (n > len - pos)
            n = len - pos;
          ok = g_markup_parse_context_parse (c, buf + pos, n, &err);
          pos += n;
        }
    }

  if (ok)
    ok = g_markup_parse_context_end_parse (c, &err);

  if (!ok)
    {
      g_string_append_printf (trace, "  ERROR[%d]: %s\n", err->code,
                              err->message);
      g_error_free (err);
    }

  g_string_append_printf (trace, "  RESULT ok=%d callbacks=%lu\n", ok, n_cb);
  char *out = g_string_free (trace, FALSE);
  g_markup_parse_context_free (c);
  return out;
}

static unsigned long n_checks, n_fail;

static void
check (const char *label, const gchar *buf, gsize len, GMarkupParseFlags flags)
{
  char *ref;
  int maxfix = len < 40 ? (int) len : 40;

  ref = run_once (buf, len, flags, 0, -1, 0);

  /* every fixed chunk size 1..maxfix */
  for (int n = 1; n <= maxfix; n++)
    {
      char *got;
      n_checks++;
      got = run_once (buf, len, flags, n, -1, 0);
      if (strcmp (ref, got) != 0)
        {
          n_fail++;
          g_print ("FAIL %s flags=%u fixed=%d\n--- ref ---\n%s\n--- got ---\n%s\n",
                   label, flags, n, ref, got);
          g_free (got);
          goto done;
        }
      g_free (got);
    }

  /* every single split point */
  for (gsize k = 1; k < len; k++)
    {
      char *got;
      n_checks++;
      got = run_once (buf, len, flags, 0, (int) k, 0);
      if (strcmp (ref, got) != 0)
        {
          n_fail++;
          g_print ("FAIL %s flags=%u split=%zu\n--- ref ---\n%s\n--- got ---\n%s\n",
                   label, flags, k, ref, got);
          g_free (got);
          goto done;
        }
      g_free (got);
    }

  /* random chunkings */
  for (unsigned s = 1; s <= 30; s++)
    {
      char *got;
      n_checks++;
      got = run_once (buf, len, flags, -1, -1, s);
      if (strcmp (ref, got) != 0)
        {
          n_fail++;
          g_print ("FAIL %s flags=%u rand=%u\n--- ref ---\n%s\n--- got ---\n%s\n",
                   label, flags, s, ref, got);
          g_free (got);
          goto done;
        }
      g_free (got);
    }

done:
  g_free (ref);
}

int
main (void)
{
  const GMarkupParseFlags flagset[] = {
    0,
    G_MARKUP_TREAT_CDATA_AS_TEXT,
    G_MARKUP_IGNORE_QUALIFIED,
    G_MARKUP_PREFIX_ERROR_POSITION,
    G_MARKUP_TREAT_CDATA_AS_TEXT | G_MARKUP_PREFIX_ERROR_POSITION,
    G_MARKUP_IGNORE_QUALIFIED | G_MARKUP_PREFIX_ERROR_POSITION
  };

  const char *valid[] = {
    "<a/>",
    "<a></a>",
    "<a x='1'>y</a>",
    "<a x=\"1\" y='2' z='v'>text</a>",
    "<a>line1\nline2\nline3</a>",
    "<a>  mixed <b>bold</b> tail </a>",
    "<a><b><c><d>deep</d></c></b></a>",
    "<outer>\n  <inner a=\"1\"\n         b='2'/>\n</outer>",
    "<?xml version=\"1.0\"?>\n<root/>",
    "<!-- a comment -->\n<r/>",
    "<!-- comment with > arrow --><r/>",
    "<?pi data?><r/>",
    "<!DOCTYPE r><r/>",
    "<r><![CDATA[raw <data> & stuff]]></r>",
    "<r>ent &amp; &lt; &gt; &quot; &apos; end</r>",
    "<r>num &#65; &#x42; &#x2d;</r>",
    "<r>cr\rlf\ncrlf\r\ntab\tx</r>",
    "<r a=\"line1&#10;line2&#9;tab\"/>",
    "<r>a='\t\n\r' normalized</r>",
    "<ns:root xmlns:ns=\"u\"><ns:child ns:attr=\"v\"/></ns:root>",
    "<r>café 中文 \U0001f600</r>",
    "\xef\xbb\xbf<r>bom</r>",
    "<r><![CDATA[ ]]></r><r/>",
    "<a>  </a>",
    "<r>x</r>\n<r>y</r>\n<r>z</r>",
  };

  const char *invalid[] = {
    "<a><b></a></b>",
    "<a></b>",
    "<",
    "<a",
    "<a x",
    "<a x=",
    "<a x='unterminated",
    "<a>unterminated &amp",
    "<a>&badentity;</a>",
    "<a>&#xyz;</a>",
    "<a>&#999999999999;</a>",
    "<a>&;</a>",
    "<a>text",
    "</a>",
    "<1bad/>",
    "<a b@d=\"1\"/>",
    "<!DOCTYPE r><r>",
    "<!-- never closed",
    "<r>\xff\xfe bad utf8</r>",
    "<a>stray < char</a>",
    "<a><![CDATA[ never closed ]></a>",
    "   ",
    "",
  };

  for (unsigned f = 0; f < G_N_ELEMENTS (flagset); f++)
    {
      for (unsigned i = 0; i < G_N_ELEMENTS (valid); i++)
        check ("valid", valid[i], strlen (valid[i]), flagset[f]);
      for (unsigned i = 0; i < G_N_ELEMENTS (invalid); i++)
        check ("invalid", invalid[i], strlen (invalid[i]), flagset[f]);
    }

  g_print ("\nchecks=%lu failures=%lu\n", n_checks, n_fail);
  return n_fail ? 1 : 0;
}
