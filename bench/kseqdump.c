#include <stdio.h>
#include <stdlib.h>
#include <zlib.h>
#include "kseq.h"
KSEQ_INIT(gzFile, gzread)
int main(int argc, char **argv)
{
	gzFile fp = gzopen(argv[1], "r");
	kseq_t *s = kseq_init(fp);
	int64_t l;
	while ((l = kseq_read(s)) >= 0)
		printf("REC %s\t%ld\t%ld fastq=%d\n", s->name.s, (long)s->seq.l, (long)s->qual.l, s->is_fastq);
	printf("FINAL %ld\n", (long)l);
	kseq_destroy(s); gzclose(fp);
	return 0;
}
