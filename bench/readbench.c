#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
int main(int argc, char **argv)
{
	int fd = open(argv[1], O_RDONLY);
	static char buf[65536];
	ssize_t n; long tot = 0;
	while ((n = read(fd, buf, sizeof buf)) > 0) tot += n;
	close(fd);
	fprintf(stderr, "read %ld bytes\n", tot);
	return 0;
}
