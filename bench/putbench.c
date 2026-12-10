#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv)
{
	int mode = argc > 1 ? atoi(argv[1]) : 0;
	long i, n = 6000000;
	char buf[64];
	memset(buf, 'A', sizeof(buf));
	if (mode == 0)
		for (i = 0; i < n; ++i) putchar('A');
	else if (mode == 1)
		for (i = 0; i < n; ++i) putchar_unlocked('A');
	else
		for (i = 0; i < n; i += 64) fwrite(buf, 1, 64, stdout);
	return 0;
}
