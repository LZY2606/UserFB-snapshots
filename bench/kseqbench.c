/* micro-benchmark: read through a FASTA/Q file with kseq, discard records */
#include <stdio.h>
#include <stdlib.h>
#include <zlib.h>
#include "kseq.h"
KSEQ_INIT(gzFile, gzread)
int main(int argc, char **argv)
{
	gzFile fp;
	kseq_t *seq;
	int64_t l;
	long n = 0, bases = 0;
	fp = gzopen(argv[1], "r");
	if (!fp) return 1;
	seq = kseq_init(fp);
	while ((l = kseq_read(seq)) >= 0) { ++n; bases += l; }
	fprintf(stderr, "records=%ld bases=%ld\n", n, bases);
	kseq_destroy(seq);
	gzclose(fp);
	return 0;
}
