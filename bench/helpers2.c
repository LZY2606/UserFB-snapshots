/* ---- buffered output --------------------------------------------------- */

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

/* Sequence or quality slice [beg, beg+n) with subseq's line wrapping. */
static void subout_data(subout_t *o, const char *s, int64_t beg, int64_t n, int line, int tab)
{
	if (n > 0) {
		if (!tab) {
			if (line > 0) {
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
		} else {
			subout_put(o, s + beg, (size_t)n);
		}
	}
	subout_putc(o, '\n');
}

/* ---- streaming FASTA/Q reader ----------------------------------------- */

/* Reproduces kseq_read()'s record semantics (FASTA and FASTQ mixed in one
 * file, CRLF endings, empty lines and records, truncated quality strings)
 * but copies sequence/quality bytes only for records the caller keeps. */
typedef struct {
	kstream_t *ks;
	int last_char;
} xseq_t;

static int xs_fill(kstream_t *ks)
{
	if (ks_err(ks)) return -3;
	if (ks->begin < ks->end) return 1;
	if (ks->is_eof) return -1;
	ks->begin = 0;
	ks->end = gzread(ks->f, ks->buf, 16384);
	if (ks->end == 0) { ks->is_eof = 1; return -1; }
	if (ks->end < 0) { ks->is_eof = 1; return -3; }
	return 1;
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

/* Consume one line: bytes up to '\n' (excluded), appended to dst if non-NULL.
 * *pn is the raw byte count, *plast/*psecond its last two bytes.  Returns 1
 * for a line, 0 at EOF before any byte, -3 on stream error. */
static int xs_line(kstream_t *ks, kstring_t *dst, size_t *pn, unsigned char *plast, unsigned char *psecond)
{
	size_t n = 0;
	unsigned char last = 0, second = 0;
	for (;;) {
		int rr = xs_fill(ks);
		unsigned char *nl;
		size_t take;
		if (rr == -3) return -3;
		if (rr == -1) {
			if (n == 0) {
				*pn = 0; *plast = 0; *psecond = 0;
				return 0;
			}
			break;
		}
		nl = (unsigned char*)memchr(ks->buf + ks->begin, '\n', ks->end - ks->begin);
		take = nl? (size_t)(nl - (ks->buf + ks->begin)) : (size_t)(ks->end - ks->begin);
		if (take) {
			if (dst) {
				xs_reserve(dst, dst->l + take + 1);
				memcpy(dst->s + dst->l, ks->buf + ks->begin, take);
				dst->l += take;
			}
			second = take >= 2? ks->buf[ks->begin + take - 2] : last;
			last = ks->buf[ks->begin + take - 1];
			n += take;
		}
		ks->begin += take;
		if (nl) { ++ks->begin; break; }
	}
	*pn = n; *plast = last; *psecond = second;
	return 1;
}

/* kseq's name field: bytes up to the first whitespace character. */
static int64_t xs_name(kstream_t *ks, kstring_t *str, int *dret)
{
	int got = 0;
	*dret = 0;
	str->l = 0;
	for (;;) {
		int i, rr = xs_fill(ks);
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
	if (str->s == 0) xs_reserve(str, 1);
	str->s[str->l] = 0;
	return (int64_t)str->l;
}

/* Header: returns 1 with name/comment filled, -1 at EOF, -3 on error. */
static int xs_header(xseq_t *x, kseq_t *seq)
{
	kstream_t *ks = x->ks;
	int c, dret, rr;
	seq->comment.l = seq->seq.l = seq->qual.l = 0;
	if (x->last_char == 0) {
		for (;;) {
			rr = xs_fill(ks);
			if (rr == -3) return -3;
			if (rr == -1) return -1;
			c = ks->buf[ks->begin++];
			if (c == '>' || c == '@') break;
		}
		x->last_char = c;
	}
	rr = (int)xs_name(ks, &seq->name, &dret);
	if (rr < 0) return rr;
	if (dret != '\n') { /* comment runs to the end of the line */
		size_t raw;
		unsigned char last, second;
		rr = xs_line(ks, &seq->comment, &raw, &last, &second);
		if (rr == -3) return -3;
		if (raw && seq->comment.l > 1 && last == '\r')
			seq->comment.l--, seq->comment.s[seq->comment.l] = 0;
	}
	return 1;
}

/* Body: returns the sequence length (>=0), -2 on a bad quality string, -3
 * on a stream error.  The sequence/quality are kept only when store is set. */
static int64_t xs_body(xseq_t *x, kseq_t *seq, int store)
{
	kstream_t *ks = x->ks;
	kstring_t *sbuf = store? &seq->seq : 0;
	kstring_t *qbuf = store? &seq->qual : 0;
	size_t cum = 0;
	unsigned char last = 0;
	int c, rr;

	for (;;) {
		rr = xs_fill(ks);
		if (rr == -3) return -3;
		if (rr == -1) { c = -1; break; }
		c = ks->buf[ks->begin];
		if (c == '>' || c == '@' || c == '+') {
			++ks->begin;
			x->last_char = c;
			break;
		}
		if (c == '\n') { ++ks->begin; continue; }
		{
			size_t raw;
			unsigned char lchar, second, prev = last;
			rr = xs_line(ks, sbuf, &raw, &lchar, &second);
			if (rr == -3) return -3;
			if (rr == 0) { c = -1; break; }
			if (store) cum = sbuf->l; else cum += raw;
			if (raw) {
				if (cum > 1 && lchar == '\r') { /* kseq drops one trailing CR */
					--cum;
					if (store) { sbuf->l = cum; sbuf->s[cum] = 0; }
					lchar = raw >= 2? second : prev;
				}
				last = lchar;
			}
		}
	}
	seq->seq.l = cum;
	if (c != '+') {
		seq->is_fastq = 0;
		return (int64_t)cum;
	}

	/* FASTQ: skip the rest of the '+' line, then the quality lines. */
	seq->is_fastq = 1;
	x->last_char = 0;
	{
		int err = 0;
		size_t qcum = 0;
		unsigned char qlast = 0;
		for (;;) {
			rr = xs_fill(ks);
			if (rr == -1) return -2;
			if (rr == -3) { err = 1; break; }
			c = ks->buf[ks->begin++];
			if (c == '\n') break;
		}
		if (err) { /* kseq falls through: empty sequence ends up as 0 */
			seq->qual.l = 0;
			return cum == 0? 0 : -2;
		}
		while (qcum < cum) {
			size_t raw;
			unsigned char lchar, second, prev = qlast;
			rr = xs_fill(ks);
			if (rr == -1 || rr == -3) return -2;
			rr = xs_line(ks, qbuf, &raw, &lchar, &second);
			if (rr == -3 || rr == 0) return -2;
			if (store) qcum = qbuf->l; else qcum += raw;
			if (raw) {
				if (qcum > 1 && lchar == '\r') {
					--qcum;
					if (store) { qbuf->l = qcum; qbuf->s[qcum] = 0; }
					lchar = raw >= 2? second : prev;
				}
				qlast = lchar;
			}
		}
		seq->qual.l = qcum;
		if (qcum != cum) return -2;
	}
	return (int64_t)cum;
}

int stk_subseq(int argc, char *argv[])
{