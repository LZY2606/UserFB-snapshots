/*
 * telnet-replay - feed a captured server->client telnet stream through
 * libtelnet the way the gateway does, and summarize what comes out.
 *
 *   telnet-replay [-n] [-c N | -r N] [-s SEED] FILE
 *
 *   -n       enable TELNET_FLAG_NVT_EOL
 *   -c N     call telnet_recv() with fixed N-byte chunks
 *   -r N     call telnet_recv() with random 1..N byte chunks
 *   -s SEED  seed for -r (default 1)
 *
 * Without -c/-r the whole file is passed in a single call.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/resource.h>

#include "libtelnet.h"

static const telnet_telopt_t telopts[] = {
	{ TELNET_TELOPT_BINARY, TELNET_WILL, TELNET_DO },
	{ TELNET_TELOPT_ECHO, TELNET_WONT, TELNET_DO },
	{ TELNET_TELOPT_SGA, TELNET_WILL, TELNET_DO },
	{ TELNET_TELOPT_NAWS, TELNET_WILL, TELNET_DONT },
	{ TELNET_TELOPT_TTYPE, TELNET_WILL, TELNET_DONT },
	{ TELNET_TELOPT_NEW_ENVIRON, TELNET_WILL, TELNET_DONT },
	{ TELNET_TELOPT_MSSP, TELNET_WONT, TELNET_DO },
	{ TELNET_TELOPT_ZMP, TELNET_WONT, TELNET_DO },
	{ TELNET_TELOPT_EOR, TELNET_WONT, TELNET_DO },
	{ -1, 0, 0 }
};

static const char *names[] = { "DATA", "SEND", "IAC", "WILL", "WONT", "DO",
	"DONT", "SUBNEG", "COMPRESS", "ZMP", "TTYPE", "ENVIRON", "MSSP",
	"WARNING", "ERROR" };
static unsigned long counts[15];
static unsigned long long data_bytes;
static uint64_t digest = 1469598103934665603ULL;
static int last_type = -1;

static void mix(const void *p, size_t n) {
	const unsigned char *c = p;
	while (n--) { digest ^= *c++; digest *= 1099511628211ULL; }
}

static void handler(telnet_t *telnet, telnet_event_t *ev, void *ud) {
	unsigned char t = (unsigned char)ev->type;
	(void)telnet; (void)ud;

	/* adjacent DATA events are one logical run */
	if (!(ev->type == TELNET_EV_DATA && last_type == TELNET_EV_DATA)) {
		mix(&t, 1);
		if (ev->type < 15) counts[ev->type]++;
	}
	last_type = ev->type;

	switch (ev->type) {
	case TELNET_EV_DATA:
		data_bytes += ev->data.size;
		/* fall through */
	case TELNET_EV_SEND:
		mix(ev->data.buffer, ev->data.size);
		break;
	case TELNET_EV_IAC:
		mix(&ev->iac.cmd, 1);
		break;
	case TELNET_EV_WILL: case TELNET_EV_WONT:
	case TELNET_EV_DO: case TELNET_EV_DONT:
		mix(&ev->neg.telopt, 1);
		break;
	case TELNET_EV_SUBNEGOTIATION:
		mix(&ev->sub.telopt, 1);
		mix(ev->sub.buffer, ev->sub.size);
		break;
	default:
		break;
	}
}

int main(int argc, char **argv) {
	int flags = 0, mode = 0, i;
	size_t n = 0, chunk = 0, off, len;
	unsigned long seed = 1, calls = 0;
	const char *path = 0;
	char *buf;
	FILE *f;
	telnet_t *telnet;
	struct rusage ru;

	for (i = 1; i < argc; ++i) {
		if (!strcmp(argv[i], "-n")) flags |= TELNET_FLAG_NVT_EOL;
		else if (!strcmp(argv[i], "-c") && i + 1 < argc) { mode = 'c'; chunk = strtoul(argv[++i], 0, 10); }
		else if (!strcmp(argv[i], "-r") && i + 1 < argc) { mode = 'r'; chunk = strtoul(argv[++i], 0, 10); }
		else if (!strcmp(argv[i], "-s") && i + 1 < argc) seed = strtoul(argv[++i], 0, 10);
		else path = argv[i];
	}
	if (path == 0 || (mode && chunk == 0)) {
		fprintf(stderr, "usage: %s [-n] [-c N | -r N] [-s SEED] FILE\n", argv[0]);
		return 2;
	}

	if ((f = fopen(path, "rb")) == 0) { perror(path); return 2; }
	fseek(f, 0, SEEK_END); n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
	buf = malloc(n ? n : 1);
	if (buf == 0 || fread(buf, 1, n, f) != n) { perror(path); return 2; }
	fclose(f);

	srand((unsigned)seed);
	telnet = telnet_init(telopts, handler, (unsigned char)flags, 0);
	for (off = 0; off < n; off += len) {
		len = mode == 0 ? n : mode == 'c' ? chunk : 1 + (size_t)rand() % chunk;
		if (len > n - off) len = n - off;
		telnet_recv(telnet, buf + off, len);
		++calls;
	}
	telnet_free(telnet);

	getrusage(RUSAGE_SELF, &ru);
	printf("%-7s calls=%-8lu data=%llu digest=%016llx max_rss=%ld\n",
			mode == 0 ? "whole" : mode == 'c' ? "fixed" : "random",
			calls, data_bytes, (unsigned long long)digest, (long)ru.ru_maxrss);
	printf("  ");
	for (i = 0; i < 15; ++i)
		if (counts[i]) printf(" %s=%lu", names[i], counts[i]);
	printf("\n");
	return 0;
}
