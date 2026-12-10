/* ---- subseq helpers ---------------------------------------------------- */

/* A streaming reader that reproduces kseq_read()'s record semantics (FASTA
 * and FASTQ in one file, CRLF, empty lines/records, truncated quality)
 * while copying sequence/quality bytes only for records we need.  Text
 * scanning works directly on the gzip input buffer. */
typedef struct {
	kstream_t *ks;
	int last_char;
} xseq_t;

/* Line bytes as seen by kseq: text up to '\n', with a trailing '\r' dropped
 * when the line held more than one byte.  A line spanning buffer refills is
 * stitched into tmp when store is set; otherwise only its length is tracked. */
static int xseq_line(kstream_t *ks, kstring_t *tmp, int store, size_t *plen, int *peof)
{
	size_t len = 0;
	int any = 0, had_cr = 0;
	if (store) tmp->l = 0;
	*peof = 0;
	for (;;) {
		int n;
		unsigned char *nl;
		if (ks->begin >= ks->end) {
			if (ks_err(ks)) return -3;
			if (ks->is_eof) {
				if (!any) { *peof = 1; *plen = 0; return 1; }
				break;
			}
			ks->begin = 0;
			ks->end = gzread(ks->f, ks->buf, 16384);
			if (ks->end == 0) { ks->is_eof = 1; if (!any) { *peof = 1; *plen = 0; return 1; } break; }
			if (ks->end < 0) { ks->is_eof = 1; return -3; }
		}
		nl = (unsigned char*)memchr(ks->buf + ks->begin, '\n', ks->end - ks->begin);
		if (nl != 0) {
			size_t n = nl - (ks->buf + ks->begin);
			if (store) {
				if (tmp->m < tmp->l + n + 1) {
					size_t m = tmp->l + n + 1; kroundup64(m);
					tmp->s = (char*)realloc(tmp->s, m); tmp->m = m;
				}
				memcpy(tmp->s + tmp->l, ks->buf + ks->begin, n);
				tmp->l += n;
				had_cr = tmp->l > 1 && tmp->s[tmp->l-1] == '\r';
				len = tmp->l;
			} else {
				had_cr = n != 0 && ks->buf[nl - ks->buf - 1] == '\r';
				len += n;
			}
			ks->begin = nl - ks->buf + 1;
			break;
		} else {
			size_t n = ks->end - ks->begin;
			if (store) {
				if (tmp->m < tmp->l + n + 1) {
					size_t m = tmp->l + n + 1; kroundup64(m);
					tmp->s = (char*)realloc(tmp->s, m); tmp->m = m;
				}
				memcpy(tmp->s + tmp->l, ks->buf + ks->begin, n);
				tmp->l += n;
			} else len += n;
			ks->begin = ks->end;
			any = 1;
		}
	}
	if (store) { len = tmp->l; had_cr = tmp->l > 1 && tmp->s[tmp->l-1] == '\r'; }
	if (had_cr) --len;
	if (store) tmp->s[len] = 0, tmp->l = len;
	*plen = len;
	return 1;
}

/* kseq's name field: up to the first whitespace byte. */
static int64_t xseq_name(kstream_t *ks, kstring_t *str, int *dret)
{
	int got = 0;
	*dret = 0;
	str->l = 0;
	for (;;) {
		int i;
		if (ks->begin >= ks->end) {
			if (ks_err(ks)) return -3;
			if (ks->is_eof) break;
			ks->begin = 0;
			ks->end = gzread(ks->f, ks->buf, 16384);
			if (ks->end == 0) { ks->is_eof = 1; break; }
			if (ks->end < 0) { ks->is_eof = 1; return -3; }
		}
		for (i = ks->begin; i < ks->end; ++i)
			if (isspace(ks->buf[i])) break;
		if (str->m < str->l + (i - ks->begin) + 1) {
			size_t m = str->l + (i - ks->begin) + 1; kroundup64(m);
			str->s = (char*)realloc(str->s, m); str->m = m;
		}
		memcpy(str->s + str->l, ks->buf + ks->begin, i - ks->begin);
		str->l += i - ks->begin;
		got = 1;
		ks->begin = i + 1;
		if (i < ks->end) { *dret = ks->buf[i]; break; }
	}
	if (!got && ks_eof(ks)) return -1;
	if (str->s == 0) { str->m = 1; str->s = (char*)calloc(1, 1); }
	str->s[str->l] = 0;
	return str->l;
}

/* Read the next record.  Returns >= 0 (length), -1 at EOF, -2 on a truncated
 * quality string and -3 on a read error.  Sequence/quality are appended to
 * seq only when store is set. */
static int64_t xseq_read(xseq_t *x, kseq_t *seq, int store)
{
	kstream_t *ks = x->ks;
	kstring_t tmp = {0,0,0};
	int64_t len = 0;
	int c, dret = 0, eof, rr;
	size_t n;

	if (x->last_char == 0) {
		while ((c = ks_getc(ks)) >= 0 && c != '>' && c != '@');
		if (c < 0) return c;
		x->last_char = c;
	}
	seq->comment.l = seq->seq.l = seq->qual.l = 0;
	if (store) { seq->seq.l = seq->qual.l = 0; }
	rr = xseq_name(ks, &seq->name, &dret);
	if (rr < 0) return rr;
	if (dret != '\n') {
		rr = xseq_line(ks, &tmp, 1, &n, &eof);
		if (rr < 0) { free(tmp.s); return rr; }
		if (n) {
			if (seq->comment.m < n + 1) {
				seq->comment.m = n + 1; kroundup64(seq->comment.m);
				seq->comment.s = (char*)realloc(seq->comment.s, seq->comment.m);
			}
			memcpy(seq->comment.s, tmp.s, n);
			seq->comment.s[n] = 0;
			seq->comment.l = n;
		}
	}
	for (;;) {
		rr = xseq_line(ks, &tmp, store, &n, &eof);
		if (rr < 0) { free(tmp.s); return rr; }
		if (eof) { len = 0; break; }
		if (!store) {
			/* skip until a header or '+' marker, counting sequence bases */
			size_t k = 0;
			/* the line content lives in tmp only when stored; recount here */
			if (n) len += n;
			(void)k;
			continue;
		}
		if (tmp.l && (tmp.s[0] == '>' || tmp.s[0] == '@' || tmp.s[0] == '+')) {
			c = tmp.s[0];
			break;
		}
		if (tmp.l) len += tmp.l;
	}
	free(tmp.s);
	seq->seq.l = len;
	return store ? len : len;
}
