/*
 * test_tokener_split.c
 *
 * Verify that json_tokener_parse_ex() produces exactly the same result
 * regardless of how a byte stream is split into successive calls:
 *   - fixed read sizes (1, 2, 3, ... up to 128 and larger powers),
 *   - a two-block split at every possible cut position,
 *   - deterministic random multi-block cut plans,
 *   - one byte per call.
 *
 * For each input and tokener flag set, a transcript is recorded while
 * feeding the whole buffer as a single chunk (the oracle), then every
 * other chunk plan is fed through a fresh tokener using the same
 * gateway-style loop as apps/json_parse.c (re-calling parse_ex() on the
 * unconsumed tail of each chunk, converting parse_end into a full-stream
 * offset, and doing the final "" flush).  The transcripts must match
 * byte-for-byte: every parsed value (serialized PLAIN), and any terminal
 * error (enum, full-stream offset and offending byte).
 *
 * With no arguments the built-in adversarial battery is run (this is what
 * the ctest wrapper uses).  Regular files passed on the command line are
 * additionally exercised, which is handy for replaying recorded streams.
 * A "--exhaustive" argument enables every two-block cut even for large
 * files and more random plans.
 *
 * Pure C99, no dependencies beyond json-c and libc.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/stat.h>

#include "json_tokener.h"
#include "json_object.h"

/* ---------------- dynamic byte buffer for transcripts / inputs ---------- */

typedef struct
{
	unsigned char *buf;
	size_t len;
	size_t cap;
} DBuf;

static void dbuf_init(DBuf *b)
{
	b->buf = NULL;
	b->len = 0;
	b->cap = 0;
}

static void dbuf_reserve(DBuf *b, size_t need)
{
	if (need <= b->cap)
		return;
	size_t cap = b->cap ? b->cap : 64;
	while (cap < need)
		cap *= 2;
	unsigned char *nb = (unsigned char *)realloc(b->buf, cap);
	if (!nb)
	{
		fprintf(stderr, "out of memory growing buffer to %zu\n", cap);
		exit(2);
	}
	b->buf = nb;
	b->cap = cap;
}

static void dbuf_put(DBuf *b, const void *p, size_t n)
{
	dbuf_reserve(b, b->len + n + 1);
	memcpy(b->buf + b->len, p, n);
	b->len += n;
	b->buf[b->len] = '\0';
}

static void dbuf_str(DBuf *b, const char *s)
{
	dbuf_put(b, s, strlen(s));
}

static void dbuf_printf(DBuf *b, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	dbuf_reserve(b, b->len + (size_t)n + 1);
	va_start(ap, fmt);
	vsnprintf((char *)b->buf + b->len, (size_t)n + 1, fmt, ap);
	va_end(ap);
	b->len += (size_t)n;
	b->buf[b->len] = '\0';
}

static void dbuf_free(DBuf *b)
{
	free(b->buf);
	b->buf = NULL;
	b->len = b->cap = 0;
}

/* ---------------- deterministic PRNG ----------------------------------- */

static uint64_t rng_next(uint64_t *state)
{
	uint64_t x = *state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return x;
}

/* ---------------- transcript recording ---------------------------------- */

typedef struct
{
	DBuf text;
} Transcript;

static void tr_value(Transcript *t, const char *s)
{
	/* Length-prefixed so serialized content (which may contain spaces
	 * and escaped sequences) cannot be ambiguous. */
	dbuf_printf(&t->text, "V%zu ", strlen(s));
	dbuf_str(&t->text, s);
	dbuf_str(&t->text, "\n");
}

static void tr_error(Transcript *t, enum json_tokener_error err, size_t off,
                     unsigned char byte)
{
	dbuf_printf(&t->text, "E%d %zu %02x\n", (int)err, off, (unsigned)byte);
}

/* ---------------- chunk plans ------------------------------------------- */

typedef struct
{
	size_t *sizes;
	size_t n;
	size_t cap;
	char desc[80];
} Plan;

static void plan_init(Plan *p, const char *desc)
{
	memset(p, 0, sizeof(*p));
	snprintf(p->desc, sizeof(p->desc), "%s", desc);
}

static void plan_add(Plan *p, size_t s)
{
	if (p->n == p->cap)
	{
		size_t ncap = p->cap ? p->cap * 2 : 16;
		size_t *ns = (size_t *)realloc(p->sizes, ncap * sizeof(size_t));
		if (!ns)
		{
			fprintf(stderr, "out of memory for plan\n");
			exit(2);
		}
		p->sizes = ns;
		p->cap = ncap;
	}
	p->sizes[p->n++] = s;
}

static void plan_free(Plan *p)
{
	free(p->sizes);
	p->sizes = NULL;
	p->n = p->cap = 0;
}

/* ---------------- the gateway-style feeder ----------------------------- */

/*
 * Feed data[] according to the chunk plan (chunks[i] is the size of the
 * i-th read; their sum must equal len).  Mirrors parseit() in
 * apps/json_parse.c, including the inner tail loop and final flush.
 */
static void run_plan(const unsigned char *data, size_t len, int flags,
                     const size_t *chunks, size_t nchunks, Transcript *tr)
{
	struct json_tokener *tok = json_tokener_new_ex(JSON_TOKENER_DEFAULT_DEPTH);
	if (!tok)
	{
		fprintf(stderr, "json_tokener_new_ex failed\n");
		exit(2);
	}
	json_tokener_set_flags(tok, flags);

	size_t base = 0; /* global offset of the start of the current chunk */
	for (size_t ci = 0; ci < nchunks; ci++)
	{
		size_t clen = chunks[ci];
		const unsigned char *chunk = data + base;
		size_t pos = 0;
		while (pos != clen)
		{
			struct json_object *obj = json_tokener_parse_ex(
			    tok, (const char *)(chunk + pos), (int)(clen - pos));
			enum json_tokener_error jerr = json_tokener_get_error(tok);
			size_t pend = json_tokener_get_parse_end(tok);
			size_t goff = base + pos + pend;

			if (obj == NULL && jerr != json_tokener_continue)
			{
				unsigned char b = (goff < len) ? data[goff] : 0;
				tr_error(tr, jerr, goff, b);
				json_tokener_free(tok);
				return;
			}
			if (obj != NULL)
			{
				const char *out =
				    json_object_to_json_string_ext(obj, JSON_C_TO_STRING_PLAIN);
				tr_value(tr, out ? out : "");
				json_object_put(obj);
			}
			if (pend == 0)
			{
				/* Progress must always be made; otherwise the caller loop
				 * would spin.  Record a synthetic failure for diagnosis. */
				tr_error(tr, json_tokener_error_parse_unexpected, goff, 0);
				json_tokener_free(tok);
				return;
			}
			pos += pend;
			if (pos > clen)
			{
				tr_error(tr, json_tokener_error_size, goff, 0);
				json_tokener_free(tok);
				return;
			}
		}
		base += clen;
	}

	/* End-of-input flush, same as apps/json_parse.c. */
	if (json_tokener_get_error(tok) == json_tokener_continue)
	{
		struct json_object *obj = json_tokener_parse_ex(tok, "", 1);
		if (obj != NULL)
		{
			const char *out =
			    json_object_to_json_string_ext(obj, JSON_C_TO_STRING_PLAIN);
			tr_value(tr, out ? out : "");
			json_object_put(obj);
		}
		if (json_tokener_get_error(tok) != json_tokener_success)
			tr_error(tr, json_tokener_get_error(tok), len, 0);
	}
	json_tokener_free(tok);
}

/* ---------------- plan comparison -------------------------------------- */

static int transcripts_equal(const Transcript *a, const Transcript *b)
{
	return a->text.len == b->text.len &&
	       memcmp(a->text.buf, b->text.buf, a->text.len) == 0;
}

static int check_plan(const char *iname, size_t ilen, int flags,
                      const Transcript *oracle, const Plan *p,
                      const unsigned char *data, long *nchecks)
{
	Transcript got;
	memset(&got, 0, sizeof(got));
	dbuf_init(&got.text);
	run_plan(data, ilen, flags, p->sizes, p->n, &got);
	(*nchecks)++;
	if (!transcripts_equal(oracle, &got))
	{
		printf("MISMATCH input=%s flags=0x%x plan=%s\n", iname, (unsigned)flags,
		       p->desc);
		printf("--- oracle transcript (%zu bytes) ---\n", oracle->text.len);
		fwrite(oracle->text.buf, 1, oracle->text.len, stdout);
		printf("--- chunked transcript (%zu bytes) ---\n", got.text.len);
		fwrite(got.text.buf, 1, got.text.len, stdout);
		dbuf_free(&got.text);
		return 1;
	}
	dbuf_free(&got.text);
	return 0;
}

/* Build a random multi-cut plan with k segments from sorted cut points. */
static void make_random_plan(Plan *p, size_t len, int trial)
{
	if (len == 0)
	{
		plan_init(p, "random-empty");
		plan_add(p, 0);
		return;
	}
	uint64_t st = 0x123456789abcdef0ULL ^ (uint64_t)len * 0x9e3779b97f4a7c15ULL ^
	              (uint64_t)trial * 0xbf58476d1ce4e5b9ULL;
	size_t maxk = len < 48 ? len : 48;
	size_t k = 2 + (size_t)(rng_next(&st) % (maxk > 1 ? maxk - 1 : 1));
	if (k > len)
		k = len;
	if (k <= 1)
	{
		plan_init(p, "random-1");
		plan_add(p, len);
		return;
	}
	size_t cuts[64];
	size_t nc = 0;
	for (size_t i = 0; i < k - 1; i++)
	{
		size_t c = 1 + (size_t)(rng_next(&st) % (len - 1));
		/* insertion-sort the cut list (tiny) */
		size_t j = nc;
		while (j > 0 && cuts[j - 1] > c)
		{
			cuts[j] = cuts[j - 1];
			j--;
		}
		cuts[j] = c;
		nc++;
		/* de-duplicate adjacent equal cuts */
		if (nc >= 2 && cuts[nc - 1] == cuts[nc - 2])
			nc--;
	}
	plan_init(p, "random");
	size_t prev = 0;
	for (size_t i = 0; i < nc; i++)
	{
		plan_add(p, cuts[i] - prev);
		prev = cuts[i];
	}
	plan_add(p, len - prev);
	snprintf(p->desc, sizeof(p->desc), "random-%zu-segments", p->n);
}

static int exercise_input(const char *name, const unsigned char *data, size_t len,
                          int flags, int exhaustive, long *nplans)
{
	Transcript oracle;
	memset(&oracle, 0, sizeof(oracle));
	dbuf_init(&oracle.text);
	Plan one;
	plan_init(&one, "one-chunk");
	plan_add(&one, len);
	run_plan(data, len, flags, one.sizes, one.n, &oracle);
	plan_free(&one);

	long checks = 0;
	int rc = 0;
	Plan p;

	/* Fixed read sizes 1..min(128,len). */
	size_t maxfix = len < 128 ? len : 128;
	for (size_t bs = 1; bs <= maxfix && rc == 0; bs++)
	{
		plan_init(&p, "fixed");
		snprintf(p.desc, sizeof(p.desc), "fixed-%zu", bs);
		for (size_t off = 0; off < len; off += bs)
			plan_add(&p, (off + bs <= len) ? bs : len - off);
		rc = check_plan(name, len, flags, &oracle, &p, data, &checks);
		plan_free(&p);
	}
	static const size_t bigbs[] = {129, 256, 512, 1024, 4096, 8192, 32768};
	for (size_t i = 0; i < sizeof(bigbs) / sizeof(bigbs[0]) && rc == 0; i++)
	{
		if (bigbs[i] > len)
			continue;
		plan_init(&p, "fixed");
		snprintf(p.desc, sizeof(p.desc), "fixed-%zu", bigbs[i]);
		for (size_t off = 0; off < len; off += bigbs[i])
			plan_add(&p, (off + bigbs[i] <= len) ? bigbs[i] : len - off);
		rc = check_plan(name, len, flags, &oracle, &p, data, &checks);
		plan_free(&p);
	}

	/* Byte-at-a-time (only for inputs where the plan array is reasonable). */
	if (len > 0 && len <= 200000 && rc == 0)
	{
		plan_init(&p, "byte-at-a-time");
		for (size_t i = 0; i < len; i++)
			plan_add(&p, 1);
		rc = check_plan(name, len, flags, &oracle, &p, data, &checks);
		plan_free(&p);
	}

	/* Every possible two-block cut (bounded for huge inputs). */
	size_t exmax = exhaustive ? len : (len <= 2500 ? len : 0);
	for (size_t cut = 1; cut < exmax && rc == 0; cut++)
	{
		plan_init(&p, "two-cut");
		snprintf(p.desc, sizeof(p.desc), "two-cut-%zu", cut);
		plan_add(&p, cut);
		plan_add(&p, len - cut);
		rc = check_plan(name, len, flags, &oracle, &p, data, &checks);
		plan_free(&p);
	}

	/* Deterministic random multi-block plans. */
	int nrandom = exhaustive ? 400 : 128;
	for (int t = 0; t < nrandom && rc == 0; t++)
	{
		make_random_plan(&p, len, t);
		rc = check_plan(name, len, flags, &oracle, &p, data, &checks);
		plan_free(&p);
	}

	dbuf_free(&oracle.text);
	*nplans += checks;
	if (rc == 0)
		printf("  ok  %-28s flags=0x%-3x %5ld plans\n", name, (unsigned)flags, checks);
	return rc;
}

/* ---------------- synthetic input battery ------------------------------- */

typedef struct
{
	const char *name;
	DBuf data;
	int single_value; /* STRICT without ALLOW_TRAILING is meaningful */
} Input;

static void add_u_escape(DBuf *b, unsigned code)
{
	static const char hex[] = "0123456789abcdef";
	char e[7];
	e[0] = '\\';
	e[1] = 'u';
	e[2] = hex[(code >> 12) & 0xf];
	e[3] = hex[(code >> 8) & 0xf];
	e[4] = hex[(code >> 4) & 0xf];
	e[5] = hex[code & 0xf];
	e[6] = '\0';
	dbuf_str(b, e);
}

static Input make_literal_input(const char *name, const char *json, int single)
{
	Input in;
	in.name = name;
	in.single_value = single;
	dbuf_init(&in.data);
	dbuf_str(&in.data, json);
	return in;
}

/* Build a long string value packed with every kind of escape and boundary
 * hostile pattern, inside a small object. */
static Input make_long_escape_input(void)
{
	Input in;
	in.name = "long-mixed-escapes";
	in.single_value = 1;
	dbuf_init(&in.data);
	dbuf_str(&in.data, "{\"html\":\"");
	for (int i = 0; i < 3000; i++)
	{
		add_u_escape(&in.data, (unsigned)(0x41 + (i % 26))); /* \u0041.. */
		if (i % 7 == 0)
			dbuf_str(&in.data, "\\\""); /* escaped quote */
		if (i % 11 == 0)
			dbuf_str(&in.data, "\\\\"); /* escaped backslash */
		if (i % 13 == 0)
			add_u_escape(&in.data, 0x2192); /* -> */
		if (i % 17 == 0)
		{
			add_u_escape(&in.data, 0xD83D); /* high surrogate */
			add_u_escape(&in.data, 0xDE80); /* low surrogate (rocket) */
		}
		if (i % 19 == 0)
			dbuf_str(&in.data, "\\n\\t");
	}
	dbuf_str(&in.data, "\"}");
	return in;
}

static Input make_long_plain_string(void)
{
	Input in;
	in.name = "long-plain-string";
	in.single_value = 1;
	dbuf_init(&in.data);
	dbuf_str(&in.data, "\"");
	for (int i = 0; i < 6000; i++)
		dbuf_put(&in.data, "A", 1);
	dbuf_str(&in.data, "\"");
	return in;
}

/* NDJSON-like multi-record stream mirroring the gateway workload. */
static Input make_ndjson_input(void)
{
	Input in;
	in.name = "synthetic-ndjson";
	in.single_value = 0;
	dbuf_init(&in.data);
	for (int r = 0; r < 40; r++)
	{
		dbuf_printf(&in.data,
		             "{\"id\":\"call_%04d\",\"function\":{\"name\":\"edit\","
		             "\"arguments\":\"{\\\"file\\\":\\\"pkg/%d.go\\\","
		             "\\\"diff\\\":\\\"line %d "
		             "\\u2192 \\u0041\\\\\\\"q\\\\\\\" "
		             "\\uD83D\\uDE80 end\\\\n\\\"},"
		             "\"html\":\"",
		             r, r, r);
		for (int k = 0; k < 40; k++)
		{
			if (k % 3 == 0)
				add_u_escape(&in.data, 0x003c); /* < */
			else if (k % 3 == 1)
				dbuf_str(&in.data, "<a href=\"/x?a=1&b=");
			else
				add_u_escape(&in.data, (unsigned)(0x0040 + (k % 26)));
		}
		dbuf_str(&in.data, "\"}}\n");
	}
	/* Final record with the same malformed \u00G1 pattern as the recorded
	 * stream, plus escaped "payload" runs. */
	dbuf_str(&in.data,
	         "{\"id\":\"call_bad\",\"arguments\":\"payload \\\"payload "
	         "\\\"payload \\\"\\u00G1 tail\"}}\n");
	return in;
}

static Input make_deep_input(int levels, const char *name)
{
	Input in;
	in.name = name;
	in.single_value = 1;
	dbuf_init(&in.data);
	for (int i = 0; i < levels; i++)
		dbuf_str(&in.data, "[");
	dbuf_str(&in.data, "1");
	for (int i = 0; i < levels; i++)
		dbuf_str(&in.data, "]");
	return in;
}

static int run_battery(int exhaustive)
{
	Input inputs[64];
	int ninput = 0;

	inputs[ninput++] = make_literal_input("empty", "", 1);
	inputs[ninput++] = make_literal_input("scalar-null", "null", 1);
	inputs[ninput++] = make_literal_input("scalar-true", "true", 1);
	inputs[ninput++] = make_literal_input("scalar-false", "false", 1);
	inputs[ninput++] = make_literal_input("scalar-nan", "NaN", 1);
	inputs[ninput++] = make_literal_input("scalar-infinity", "Infinity", 1);
	inputs[ninput++] = make_literal_input("scalar-neg-infinity", "-Infinity", 1);
	inputs[ninput++] = make_literal_input("number-int", "42", 1);
	inputs[ninput++] = make_literal_input("number-neg", "-123456789", 1);
	inputs[ninput++] = make_literal_input("number-float", "1.5", 1);
	inputs[ninput++] = make_literal_input("number-exp", "1.25e-2", 1);
	inputs[ninput++] = make_literal_input("number-big", "100000000000000000000", 1);
	inputs[ninput++] = make_literal_input("string-plain", "\"hello world\"", 1);
	inputs[ninput++] =
	    make_literal_input("string-all-escapes",
	                       "\"\\u0041\\u00e9\\u0100\\uD83D\\uDE00\\/\\\\\\\""
	                       "\\b\\f\\n\\r\\t\"",
	                       1);
	inputs[ninput++] = make_literal_input("string-single-quote", "'single quoted'", 1);
	inputs[ninput++] = make_literal_input("bad-u-G", "{\"x\":\"\\u00G1\"}", 1);
	inputs[ninput++] = make_literal_input("bad-u-short", "\"\\u12\"", 1);
	inputs[ninput++] = make_literal_input("bad-u-z", "\"\\uZZZZ\"", 1);
	inputs[ninput++] = make_literal_input("bad-escape-x", "\"a\\xb\"", 1);
	inputs[ninput++] = make_literal_input("truncated-backslash", "{\"a\":\"x\\", 1);
	inputs[ninput++] = make_literal_input("key-nul-escape", "{\"\\u0000\":\"x\"}", 1);
	inputs[ninput++] = make_literal_input("lone-high-surrogate", "\"\\uD800\"", 1);
	inputs[ninput++] = make_literal_input("lone-low-surrogate", "\"\\uDC00\"", 1);
	inputs[ninput++] = make_literal_input("raw-utf8", "{\"s\":\"h\xc3\xa9 \xf0\x9f\x9a\x80\"}", 1);
	inputs[ninput++] = make_literal_input("strict-bad-leading-zero", "{\"n\":01}", 1);
	inputs[ninput++] = make_literal_input("strict-bad-frac", "{\"n\":1.}", 1);
	inputs[ninput++] = make_literal_input("strict-bad-exp", "{\"n\":1e}", 1);
	inputs[ninput++] = make_literal_input("comment-leading", "/* head */ {\"a\":1}", 1);
	inputs[ninput++] = make_literal_input("comment-between",
	                                      "{\"a\":1} /* c */ {\"b\":2}", 0);
	inputs[ninput++] =
	    make_literal_input("nested-object",
	                      "{\"a\":[1,2,{\"b\":{\"c\":[true,null,\"x\"]}}]}", 1);
	inputs[ninput++] = make_deep_input(20, "deep-20");
	inputs[ninput++] = make_deep_input(45, "deep-45");
	inputs[ninput++] = make_long_plain_string();
	inputs[ninput++] = make_long_escape_input();
	inputs[ninput++] = make_ndjson_input();

	long total_plans = 0;
	int rc = 0;
	for (int i = 0; i < ninput && rc == 0; i++)
	{
		/* Default (lenient) flags and the json_parse -s combination
		 * (STRICT + ALLOW_TRAILING_CHARS) apply to every stream. */
		const int flagsets[3] = {0, JSON_TOKENER_STRICT,
		                         JSON_TOKENER_STRICT | JSON_TOKENER_ALLOW_TRAILING_CHARS};
		for (unsigned fi = 0; fi < 3 && rc == 0; fi++)
		{
			int flags = flagsets[fi];
			if (flags == JSON_TOKENER_STRICT && !inputs[i].single_value)
				continue;
			rc = exercise_input(inputs[i].name, inputs[i].data.buf, inputs[i].data.len,
			                    flags, exhaustive, &total_plans);
		}
		/* UTF-8 validation flag on the raw-UTF8 input (with and without
		 * STRICT) to exercise cross-call sequence state. */
		if (strcmp(inputs[i].name, "raw-utf8") == 0 && rc == 0)
		{
			rc = exercise_input(inputs[i].name, inputs[i].data.buf, inputs[i].data.len,
			                    JSON_TOKENER_VALIDATE_UTF8, exhaustive, &total_plans);
			if (rc == 0)
				rc = exercise_input(inputs[i].name, inputs[i].data.buf,
				                    inputs[i].data.len,
				                    JSON_TOKENER_VALIDATE_UTF8 | JSON_TOKENER_STRICT,
				                    exhaustive, &total_plans);
		}
		dbuf_free(&inputs[i].data);
	}

	if (rc == 0)
		printf("test_tokener_split: ALL SPLIT PLANS MATCH (%d inputs, %ld plan-runs)\n",
		       ninput, total_plans);
	else
		printf("test_tokener_split: FAILURE\n");
	return rc;
}

static int exercise_file(const char *path, int exhaustive)
{
	struct stat st;
	if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
		return 0; /* ignore directories (e.g. srcdir from the .test wrapper) */
	FILE *f = fopen(path, "rb");
	if (!f)
	{
		fprintf(stderr, "cannot open %s\n", path);
		return 2;
	}
	size_t sz = (size_t)st.st_size;
	unsigned char *data = (unsigned char *)malloc(sz ? sz : 1);
	if (!data)
	{
		fclose(f);
		return 2;
	}
	size_t rd = fread(data, 1, sz, f);
	fclose(f);
	if (rd != sz)
	{
		free(data);
		return 2;
	}
	long plans = 0;
	int rc = 0;
	const int flagsets[2] = {0, JSON_TOKENER_STRICT | JSON_TOKENER_ALLOW_TRAILING_CHARS};
	for (unsigned i = 0; i < 2 && rc == 0; i++)
		rc = exercise_input(path, data, rd, flagsets[i], exhaustive, &plans);
	if (rc == 0)
		printf("test_tokener_split: file %s matched (%ld plan-runs)\n", path, plans);
	free(data);
	return rc;
}

int main(int argc, char **argv)
{
	int exhaustive = 0;
	int file_rc = 0;
	for (int i = 1; i < argc; i++)
	{
		if (strcmp(argv[i], "--exhaustive") == 0)
		{
			exhaustive = 1;
			continue;
		}
		int rc = exercise_file(argv[i], exhaustive);
		if (rc != 0)
			file_rc = rc;
	}
	int battery_rc = run_battery(exhaustive);
	return (battery_rc != 0 || file_rc != 0) ? 1 : 0;
}
