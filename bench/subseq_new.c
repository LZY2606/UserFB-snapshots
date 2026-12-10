int stk_subseq(int argc, char *argv[])
{
	khash_t(reg) *h = kh_init(reg);
	gzFile fp;
	xseq_t *x;
	kseq_t *seq;
	int64_t i, j, seq_max = 0;
	int c, is_tab = 0, line = 0, do_strand = 0;
	char *seq_buf = 0;
	subout_t out;
	khint_t k;
	while ((c = getopt(argc, argv, "tl:s")) >= 0) {
		switch (c) {
			case 't': is_tab = 1; break;
			case 's': do_strand = 1; break;
			case 'l': line = atoi(optarg); break;
		}
	}
	if (optind + 2 > argc) {
		fprintf(stderr, "Usage:   seqtk subseq [options] <in.fa> <in.bed>|<name.list>\n");
		fprintf(stderr, "Options:\n");
		fprintf(stderr, "  -t       TAB delimited output\n");
		fprintf(stderr, "  -s       strand aware\n");
		fprintf(stderr, "  -l INT   sequence line length [%d]\n", line);
		fprintf(stderr, "Note: Use 'samtools faidx' if only a few regions are intended.\n");
		return 1;
	}
	if (do_strand) h = stk_reg_read_alt(argv[optind+1]);
	else h = stk_reg_read(argv[optind+1]);
	if (h == 0) {
		fprintf(stderr, "[E::%s] failed to read the list of regions in file '%s'\n", __func__, argv[optind+1]);
		return 1;
	}
	// subseq
	fp = strcmp(argv[optind], "-")? gzopen(argv[optind], "r") : gzdopen(fileno(stdin), "r");
	if (fp == 0) {
		fprintf(stderr, "[E::%s] failed to open the input file/stream\n", __func__);
		return 1;
	}
	out.fp = stdout;
	out.cap = 1 << 16;
	out.len = 0;
	out.buf = (char*)malloc(out.cap);
	x = (xseq_t*)calloc(1, sizeof(xseq_t));
	x->ks = ks_init(fp);
	seq = kseq_init(fp); /* growable string fields for header and kept data */
	while ((c = (int)xs_header(x, seq)) > 0) {
		reglist_t *p;
		int64_t len;
		k = kh_get(reg, h, seq->name.s);
		p = k == kh_end(h)? 0 : &kh_val(h, k);
		len = xs_body(x, seq, p != 0);
		if (len < 0) break; /* truncated quality / read error: stop output */
		if (p == 0) continue;
		/* An interval requested by name only (end == INT64_MAX) would be
		 * warned about for every index; the original discards those. */
		for (i = 0; i < p->n; ++i) {
			int64_t beg = p->a[i<<1], end = p->a[i<<1|1];
			if (beg >= len) {
				fprintf(stderr, "[subseq] %s: %ld >= %ld\n", seq->name.s, beg, len);
				continue;
			}
			if (end > len) end = len;
			if (is_tab == 0) {
				char nb[64];
				int nl;
				subout_putc(&out, seq->qual.l == seq->seq.l? '@' : '>');
				subout_put(&out, seq->name.s, seq->name.l);
				if (beg > 0 || (int64_t)p->a[i<<1|1] != INT64_MAX) {
					if (end == INT64_MAX) {
						if (beg) {
							nl = snprintf(nb, sizeof nb, ":%ld", beg+1);
							subout_put(&out, nb, (size_t)nl);
						}
					} else {
						nl = snprintf(nb, sizeof nb, ":%ld-%ld", beg+1, end);
						subout_put(&out, nb, (size_t)nl);
					}
				}
				if (seq->comment.l) {
					subout_putc(&out, ' ');
					subout_put(&out, seq->comment.s, seq->comment.l);
				}
			} else {
				char nb[64];
				int nl;
				subout_put(&out, seq->name.s, seq->name.l);
				nl = snprintf(nb, sizeof nb, "\t%ld\t", beg + 1);
				subout_put(&out, nb, (size_t)nl);
			}
			if (end > len) end = len;
			if (do_strand && p->rev) { // TODO: the strand mode only works with FASTA
				if (end - beg >= seq_max) {
					seq_max = end - beg;
					kroundup64(seq_max);
					seq_buf = (char*)realloc(seq_buf, seq_max);
				}
				if (p->rev[i] < 0)
					for (j = end - 1; j >= beg; --j)
						seq_buf[end - 1 - j] = (uint8_t)seq->seq.s[j] >= 128? 'N' : comp_tab[(uint8_t)seq->seq.s[j]];
				else memcpy(seq_buf, &seq->seq.s[beg], end - beg);
				subout_putc(&out, '\n');
				subout_put(&out, seq_buf, (size_t)(end - beg));
				subout_putc(&out, '\n');
			} else {
				subout_data(&out, seq->seq.s, beg, end - beg, line, is_tab);
				if (seq->qual.l != seq->seq.l || is_tab) continue;
				subout_putc(&out, '+');
				subout_data(&out, seq->qual.s, beg, end - beg, line, 0);
			}
		}
	}
	subout_flush(&out);
	// free
	free(out.buf);
	free(seq_buf);
	kseq_destroy(seq);
	free(x->ks->buf);
	free(x->ks);
	free(x);
	gzclose(fp);
	stk_reg_destroy(h);
	return 0;
}
