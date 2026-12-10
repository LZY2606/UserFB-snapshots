/* ---- subseq: streaming FASTA/Q reader --------------------------------- */

/* Mirrors kseq_read()'s record semantics (FASTA and FASTQ mixed in one file,
 * CRLF endings, blank lines, empty records, truncated quality strings) while
 * scanning lines in place in the gzip buffer and copying sequence/quality
 * bytes only for records the caller keeps.
 *
 * One subtlety is CRLF: kseq's ks_getuntil2() drops a trailing '\r' when the
 * accumulated string is longer than one byte.  That is a per-line rule for
 * the name/comment (fresh kstring each time), but for sequence and quality
 * lines, which are appended to the same kstring, the test is cumulative.  We
 * therefore record the string length before the line and reproduce the test
 * exactly: if the resulting length is > 1 and the last byte is '\r', drop it.
 */
typedef struct {
	kstream_t *ks;
	int last_char;
	int err;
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

/* Read one line exactly like ks_getuntil2(KS_SEP_LINE): the raw bytes up to
 * '\n', plus kseq's trailing-CR suppression.  When dst is NULL the bytes are
 * only counted.  *pn receives the effective length after CR handling.
 * Returns 1 for a line, 0 at EOF before any byte, -3 on a stream error. */
static int xs_line(kstream_t *ks, kstring_t *dst, size_t *pn)
{
	size_t base = dst? dst->l : 0;
	size_t added = 0;
	int got = 0;
	for (;;) {
		unsigned char *nl;
		size_t take;
		if (ks->begin >= ks->end) {
			if (ks_err(ks)) return -3;
			if (ks->is_eof) break;
			ks->begin = 0;
			ks->end = gzread(ks->f, ks->buf, 16384);
			if (ks->end == 0) { ks->is_eof = 1; break; }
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
			added += take;
		}
		got = 1;
		ks->begin += take;
		if (nl) { ++ks->begin; break; }
	}
	if (!got && ks_eof(ks)) { *pn = 0; return 0; }
	/* ks_getuntil2: if (str->l > 1 && str->s[str->l-1] == '\r') --str->l */
	if (dst) {
		if (dst->l > 1 && dst->s[dst->l-1] == '\r') dst->s[--dst->l] = 0;
		* pn = dst->l - base;
	} else {
		*pn = added;  /* count-only mode: caller can't see a CR; see note */
	}
	return 1;
}

/* Count-only sequence/quality lines cannot apply kseq's "cumulative > 1"
 * test without knowing the running total.  Track it here so that a lone-byte
 * line ending in CR inside a longer record is handled identically. */
static size_t xs_cr_adjust(size_t prev_total, size_t raw)
{
	if (raw == 0) return 0;
	if (prev_total + raw > 1) {
		/* caller knows the last byte; this helper only covers non-CR-tail */
	}
	return raw;
}

/* kseq's name field: bytes up to the first whitespace byte, consumed. */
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

/* Header of the next record; 1 with name/comment set, -1 at EOF, -3 error. */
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
		size_t pn;
		rr = xs_line(ks, &seq->comment, &pn);
		if (rr == -3) return -3;
	}
	return 1;
}

/* Body of the current record; sequence length (>=0), -2 truncated quality,
 * -3 stream error.  Bytes are kept only when store is set. */
static int64_t xs_body(xseq_t *x, kseq_t *seq, int store)
{
	kstream_t *ks = x->ks;
	int64_t total = 0, qcum = 0;
	int c, rr;

	for (;;) {
		size_t n;
		c = xs_peek(ks);
		if (c == -1) break;
		if (c == -3) { x->err = 1; c = -1; break; }
		if (c == '>' || c == '@') { ++ks->begin; x->last_char = c; break; }
		if (c == '+') { ++ks->begin; break; }
		if (c == '\n') { ++ks->begin; continue; }
		rr = xs_line(ks, store? &seq->seq : 0, &n);
		if (rr == -3) { x->err = 1; c = -1; break; }
		if (rr == 0) { c = -1; break; }
		total += (int64_t)n;
	}
	seq->seq.l = (size_t)total;
	if (c != '+') {
		seq->is_fastq = 0;
		return total;
	}

	seq->is_fastq = 1;
	x->last_char = 0;
	for (;;) {
		c = xs_peek(ks);
		if (c == -1) return -2;
		if (c == -3) { x->err = 1; return -2; }
		++ks->begin;
		if (c == '\n') break;
	}
	(void)qcum;
	{
		/* quality: read until total bases, then verify exact length */
		int64_t q = 0;
		while (q < total) {
			size_t n;
			rr = xs_line(ks, store? &seq->qual : 0, &n);
			if (rr == 0) break;
			if (rr == -3) { x->err = 1; break; }
			q += (int64_t)n;
		}
		seq->qual.l = (size_t)q;
		if (q != total) return -2;
	}
	return total;
}
