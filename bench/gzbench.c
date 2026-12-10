#include <stdio.h>
#include <zlib.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
int main(int argc, char **argv)
{
	static char buf[16384];
	long n, tot = 0;
	if (argv[1][0] == 'f') { /* gzFile path */
		gzFile fp = gzopen(argv[2], "r");
		if (argc > 3) gzbuffer(fp, atoi(argv[3]));
		while ((n = gzread(fp, buf, sizeof buf)) > 0) tot += n;
		gzclose(fp);
	} else if (argv[1][0] == 'g') { /* raw fd, 128K reads */
		int fd = open(argv[2], O_RDONLY);
		static char big[131072];
		while ((n = read(fd, big, sizeof big)) > 0) tot += n;
		close(fd);
	} else { /* raw fd path */
		int fd = open(argv[2], O_RDONLY);
		while ((n = read(fd, buf, sizeof buf)) > 0) tot += n;
		close(fd);
	}
	fprintf(stderr, "read %ld bytes\n", tot);
	return 0;
}
