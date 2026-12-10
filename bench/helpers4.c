/* ---- subseq: buffered output ------------------------------------------ */

typedef struct {
	FILE *fp;
	char *buf;
	size_t cap, len;
} subout_t;

static void subout_flush(subout_t *o)
{
	if (o->len) {
		fwrite(o->buf, 1, o->len, o->fp);
		o->len = 0;
	}
}

static void subout_put(subout_t *o, const void *p, size_t n)
{
	if (n == 0) return;
	if (n > o->cap) {
		subout_flush(o);
		fwrite(p, 1, n, o->fp);
		return;
	}
	if (o->len + n > o->cap) subout_flush(o);
	memcpy(o->buf + o->len, p, n);
	o->len += n;
}

static void subout_putc(subout_t *o, int c)
{
	if (o->len == o->cap) subout_flush(o);
	o->buf[o->len++] = (char)c;
}

/* A sequence/quality slice [beg, beg+n), wrapped exactly as subseq always
 * has: no wrapped newlines in tab mode; otherwise one before the first
 * block, every `line' bases (line <= 0 means one block), and one at the end. */
static void subout_data(subout_t *o, const char *s, int64_t beg, int64_t n, int line, int tab)
{
	if (n > 0) {
		if (tab) {
			subout_put(o, s + beg, (size_t)n);
		} else if (line > 0) {
			int64_t j = 0;
			while (j < n) {
				int64_t c = n - j;
				if (c > line) c = line;
				subout_putc(o, '\n');
				subout_put(o, s + beg + j, (size_t)c);
				j += c;
			}
		} else {
			subout_putc(o, '\n');
			subout_put(o, s + beg, (size_t)n);
		}
	}
	subout_putc(o, '\n');
}

/* ---- subseq: streaming FASTA/Q reader --------------------------------- */

/* Mirrors kseq_read()'s record semantics (FASTA and FASTQ mixed in one file,
 * CRLF endings, blank lines, empty records, truncated quality strings) but
 * scans lines in place in the gzip buffer and copies sequence/quality bytes
 * only for records the caller keeps. */
typedef struct {
	kstream_t *ks;
	int last_char;
	int err;   /* a stream error was swallowed inside a record body */
} xseq_t;

static int xs_peek(kstream_t *ks)
{
	if (ks->begin >= ks->end) {
		if (ks_err(ks)) return -3;
		if (ks->is_eof) return -1;
		ks->begin = 0;
		ks->end = gzread(ks->f, ks->buf, 16384);
		if (ks->end == 0) { ks->is_eof = 1; return -1; }
		if (ks->end < 0) { ks->is_eof = 1; return -3; }
	}
	return ks->buf[ks->begin];
}

static void xs_reserve(kstring_t *s, size_t need)
{
	if (s->m < need) {
		size_t m = need;
		kroundup64(m);
		s->s = (char*)realloc(s->s, m);
		s->m = m;
	}
}

/* Read one line: bytes up to '\n' (excluded), appended to dst when non-NULL.
 * *pn gets the byte count and *plast the last byte (0 if empty).  Returns 1
 * for a line, 0 at EOF before any byte, -3 on a stream error. */
static int xs_line(kstream_t *ks, kstring_t *dst, size_t *pn, unsigned char *plast)
{
	size_t n = 0;
	unsigned char last = 0;
	for (;;) {
		unsigned char *nl;
		size_t take;
		if (ks->begin >= ks->end) {
			if (ks_err(ks)) return -3;
			if (ks->is_eof) {
				if (n == 0) { *pn = 0; *plast = 0; return 0; }
				break;
			}
			ks->begin = 0;
			ks->end = gzread(ks->f, ks->buf, 16384);
			if (ks->end == 0) {
				ks->is_eof = 1;
				if (n == 0) { *pn = 0; *plast = 0; return 0; }
				break;
			}
			if (ks->end < 0) { ks->is_eof = 1; return -3; }
		}
		nl = (unsigned char*)memchr(ks->buf + ks->begin, '\n', ks->end - ks->begin);
		take = nl? (size_t)(nl - (ks->buf + ks->begin)) : (size_t)(ks->end - ks->begin);
		if (take) {
			if (dst) {
				xs_reserve(dst, dst->l + take + 1);
				memcpy(dst->s + dst->l, ks->buf + ks->begin, take);
				dst->l += take;
			}
			n += take;
			last = ks->buf[ks->begin + take - 1];
		}
		ks->begin += take;
		if (nl) { ++ks->begin; break; }
	}
	if (dst) dst->s[dst->l] = 0;
	*pn = n; *plast = last;
	return 1;
}

/* kseq's name field: bytes up to the first whitespace byte, which is
 * consumed.  *dret receives the delimiter (0 at EOF). */
static int64_t xs_name(kstream_t *ks, kstring_t *str, int *dret)
{
	int got = 0;
	*dret = 0;
	str->l = 0;
	for (;;) {
		int i, rr = xs_peek(ks);
		if (rr == -3) return -3;
		if (rr == -1) break;
		for (i = ks->begin; i < ks->end; ++i)
			if (isspace(ks->buf[i])) break;
		xs_reserve(str, str->l + (i - ks->begin) + 1);
		if (i > ks->begin) {
			memcpy(str->s + str->l, ks->buf + ks->begin, i - ks->begin);
			str->l += i - ks->begin;
		}
		got = 1;
		ks->begin = i + 1;
		if (i < ks->end) { *dret = ks->buf[i]; break; }
	}
	if (!got && ks_eof(ks)) return -1;
	xs_reserve(str, str->l + 1);
	str->s[str->l] = 0;
	return (int64_t)str->l;
}

/* Header of the next record.  Returns 1 with name/comment set, -1 at EOF,
 * -3 on a stream error. */
static int xs_header(xseq_t *x, kseq_t *seq)
{
	kstream_t *ks = x->ks;
	int c, dret, rr;
	if (x->err) return -3;
	seq->comment.l = seq->seq.l = seq->qual.l = 0;
	if (x->last_char == 0) {
		for (;;) {
			c = xs_peek(ks);
			if (c == -1) return -1;
			if (c == -3) return -3;
			++ks->begin;
			if (c == '>' || c == '@') break;
		}
		x->last_char = c;
	}
	rr = (int)xs_name(ks, &seq->name, &dret);
	if (rr < 0) return rr;
	if (dret != '\n') {
		size_t n;
		unsigned char last;
		rr = xs_line(ks, &seq->comment, &n, &last);
		if (rr == -3) return -3;
		if (seq->comment.l > 1 && last == '\r')
			seq->comment.l--, seq->comment.s[seq->comment.l] = 0;
	}
	return 1;
}

/* Body of the current record.  Returns the sequence length (>= 0), -2 for a
 * truncated quality string, -3 for a stream error.  Sequence/quality bytes
 * are kept only when store is set. */
static int64_t xs_body(xseq_t *x, kseq_t *seq, int store)
{
	kstream_t *ks = x->ks;
	int64_t total = 0, qcum = 0;
	int c, rr;

	/* sequence lines until a header or '+' marker at the start of a line */
	for (;;) {
		unsigned char last;
		size_t n;
		c = xs_peek(ks);
		if (c == -1) break;
		if (c == -3) { x->err = 1; c = -1; break; } /* kseq ends the record here */
		if (c == '>' || c == '@') { ++ks->begin; x->last_char = c; break; }
		if (c == '+') { ++ks->begin; break; }
		if (c == '\n') { ++ks->begin; continue; }
		rr = xs_line(ks, store? &seq->seq : 0, &n, &last);
		if (rr == -3) { x->err = 1; c = -1; break; }
		if (rr == 0) { c = -1; break; }
		total += (int64_t)n;
		if (n && total > 1 && last == '\r') { /* kseq drops one trailing CR */
			--total;
			if (store) { seq->seq.l = (size_t)total; seq->seq.s[total] = 0; }
		}
	}
	if (store) total = (int64_t)seq->seq.l;
	seq->seq.l = (size_t)total;
	if (c != '+') {
		seq->is_fastq = 0;
		return total;
	}

	/* FASTQ: skip the rest of the '+' line, then read the quality lines */
	seq->is_fastq = 1;
	x->last_char = 0;
	for (;;) {
		c = xs_peek(ks);
		if (c == -1) return -2;               /* no quality string at all */
		if (c == -3) { x->err = 1; break; }
		++ks->begin;
		if (c == '\n') break;
	}
	if (!x->err) {
		for (;;) {
			unsigned char last;
			size_t n;
			rr = xs_line(ks, store? &seq->qual : 0, &n, &last);
			if (rr == -3) { x->err = 1; break; }
			if (rr == 0) break;
			qcum += (int64_t)n;
			if (n && qcum > 1 && last == '\r') {
				--qcum;
				if (store) { seq->qual.l = (size_t)qcum; seq->qual.s[qcum] = 0; }
			}
			if (store) qcum = (int64_t)seq->qual.l;
			if (qcum >= total) break;
		}
	}
	seq->qual.l = (size_t)qcum;
	if (qcum != total) return -2;
	return total;
}
