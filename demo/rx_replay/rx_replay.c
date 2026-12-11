// rx_replay: replays traffic patterns seen on our gateway against nng.
//
//   1. a captured batch of push messages, delivered over the socket (fd)
//      transport and over tcp;
//   2. small-message flood, reporting read calls per message;
//   3. requests routed through a chain of req/rep devices.
//
// Build: demo/rx_replay/build.sh     Run: build/rx_replay/rx_replay
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <nng/nng.h>

static _Atomic long reads;

ssize_t
readv(int fd, const struct iovec *iov, int cnt)
{
	static ssize_t (*real)(int, const struct iovec *, int);
	if (real == NULL) {
		real = dlsym(RTLD_NEXT, "readv");
	}
	atomic_fetch_add(&reads, 1);
	return real(fd, iov, cnt);
}

static void
die(const char *what, int rv)
{
	fprintf(stderr, "%s: %s\n", what, nng_strerror(rv));
	exit(1);
}

// Connect two sockets over the chosen transport.
static void
connect_pair(nng_socket a, nng_socket b, int tcp)
{
	int rv;
	if (tcp) {
		nng_listener l;
		int          port;
		char         url[64];
		if ((rv = nng_listen(b, "tcp://127.0.0.1:0", &l, 0)) != 0) {
			die("listen", rv);
		}
		nng_listener_get_int(l, NNG_OPT_BOUND_PORT, &port);
		snprintf(url, sizeof(url), "tcp://127.0.0.1:%d", port);
		if ((rv = nng_dial(a, url, NULL, 0)) != 0) {
			die("dial", rv);
		}
	} else {
		int          fds[2];
		nng_listener la, lb;
		if ((rv = nng_socket_pair(fds)) != 0) {
			die("socketpair", rv);
		}
		nng_listener_create(&la, a, "socket://");
		nng_listener_create(&lb, b, "socket://");
		nng_listener_start(la, 0);
		nng_listener_start(lb, 0);
		nng_listener_set_int(la, NNG_OPT_SOCKET_FD, fds[0]);
		nng_listener_set_int(lb, NNG_OPT_SOCKET_FD, fds[1]);
	}
}

// Message sizes from a captured batch (bytes).
static const size_t batch[] = { 120, 64, 2048, 911, 37, 4091, 300, 18,
	1500, 77, 6000, 0, 250, 33, 4096, 812, 5, 16384, 90, 0 };
#define NBATCH (sizeof(batch) / sizeof(batch[0]))

static void
replay_batch(int tcp)
{
	nng_socket push, pull;
	int        got = 0;
	nng_push0_open(&push);
	nng_pull0_open(&pull);
	nng_socket_set_ms(pull, NNG_OPT_RECVTIMEO, 2000);
	nng_socket_set_ms(push, NNG_OPT_SENDTIMEO, 2000);
	connect_pair(push, pull, tcp);
	usleep(100000);
	for (size_t i = 0; i < NBATCH; i++) {
		nng_msg *m;
		nng_msg_alloc(&m, batch[i]);
		memset(nng_msg_body(m), (int) i, batch[i]);
		if (nng_sendmsg(push, m, 0) != 0) {
			nng_msg_free(m);
		}
	}
	for (size_t i = 0; i < NBATCH; i++) {
		nng_msg *m;
		if (nng_recvmsg(pull, &m, 0) != 0) {
			break;
		}
		got++;
		nng_msg_free(m);
	}
	printf("batch over %-6s: received %d/%zu messages\n",
	    tcp ? "tcp" : "socket", got, NBATCH);
	nng_socket_close(push);
	nng_socket_close(pull);
}

static void *
sender(void *arg)
{
	nng_socket *s = arg;
	for (int i = 0; i < 20000; i++) {
		nng_msg *m;
		nng_msg_alloc(&m, 24);
		memset(nng_msg_body(m), i, 24);
		if (nng_sendmsg(*s, m, 0) != 0) {
			nng_msg_free(m);
			break;
		}
	}
	return (NULL);
}

static void
flood(int tcp)
{
	nng_socket push, pull;
	pthread_t  st;
	const int  n = 20000;
	nng_push0_open(&push);
	nng_pull0_open(&pull);
	nng_socket_set_ms(pull, NNG_OPT_RECVTIMEO, 3000);
	nng_socket_set_ms(push, NNG_OPT_SENDTIMEO, 3000);
	connect_pair(push, pull, tcp);
	usleep(100000);
	long before = atomic_load(&reads);
	int  got    = 0;
	pthread_create(&st, NULL, sender, &push);
	while (got < n) {
		nng_msg *r;
		if (nng_recvmsg(pull, &r, 0) != 0) {
			break;
		}
		got++;
		nng_msg_free(r);
	}
	long calls = atomic_load(&reads) - before;
	pthread_join(st, NULL);
	printf("flood over %-6s: %d messages, %.3f read calls/message\n",
	    tcp ? "tcp" : "socket", got, got ? (double) calls / got : 0.0);
	nng_socket_close(push);
	nng_socket_close(pull);
}

typedef struct {
	nng_socket a, b;
} devargs;

static void *
devthr(void *arg)
{
	devargs *d = arg;
	nng_device(d->a, d->b);
	return (NULL);
}

static void *
repthr(void *arg)
{
	nng_socket *s = arg;
	for (;;) {
		nng_msg *m;
		if (nng_recvmsg(*s, &m, 0) != 0) {
			return (NULL);
		}
		if (nng_sendmsg(*s, m, 0) != 0) {
			nng_msg_free(m);
		}
	}
}

static void
chain(int depth)
{
	nng_socket req, rep, front[16], back[16];
	pthread_t  th[16], rt;
	devargs    da[16];
	char       url[64];
	int        rv;

	nng_req0_open(&req);
	nng_rep0_open(&rep);
	nng_socket_set_ms(req, NNG_OPT_RECVTIMEO, 1000);
	nng_socket_set_ms(req, NNG_OPT_REQ_RESENDTIME, 60000);

	// req -> dev[0] -> dev[1] ... -> rep, all over inproc
	snprintf(url, sizeof(url), "inproc://chain-%d-%d", depth, depth);
	nng_listen(rep, url, NULL, 0);
	for (int i = 0; i < depth; i++) {
		nng_rep0_open_raw(&front[i]);
		nng_req0_open_raw(&back[i]);
		snprintf(url, sizeof(url), "inproc://chain-%d-%d", depth, i);
		nng_listen(front[i], url, NULL, 0);
		snprintf(url, sizeof(url), "inproc://chain-%d-%d", depth, i + 1);
		nng_dial(back[i], url, NULL, NNG_FLAG_NONBLOCK);
	}
	snprintf(url, sizeof(url), "inproc://chain-%d-0", depth);
	nng_dial(req, url, NULL, NNG_FLAG_NONBLOCK);
	for (int i = 0; i < depth; i++) {
		da[i].a = front[i];
		da[i].b = back[i];
		pthread_create(&th[i], NULL, devthr, &da[i]);
		pthread_detach(th[i]);
	}
	pthread_create(&rt, NULL, repthr, &rep);
	usleep(50000);

	nng_msg *m;
	nng_msg_alloc(&m, 0);
	nng_msg_append(m, "ping", 4);
	rv = nng_sendmsg(req, m, 0);
	if (rv == 0) {
		rv = nng_recvmsg(req, &m, 0);
		if (rv == 0) {
			nng_msg_free(m);
		}
	}
	printf("request through %d device(s): %s\n", depth,
	    rv == 0 ? "reply" : nng_strerror(rv));
	nng_socket_close(req);
	nng_socket_close(rep);
	for (int i = 0; i < depth; i++) {
		nng_socket_close(front[i]);
		nng_socket_close(back[i]);
	}
	pthread_detach(rt);
}

int
main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	nng_init(NULL);
	replay_batch(0);
	replay_batch(1);
	flood(0);
	flood(1);
	for (int d = 0; d <= 8; d++) {
		chain(d);
	}
	return (0);
}
