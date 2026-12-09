/*
 * Replay capture files the way the upload service reads them:
 * open, pull every packet with pcap_next_ex(), close.
 *
 * For each file prints
 *   <name> <result> packets=<n> digest=<hex> heap_peak=<bytes>
 * where <result> is "open-error", "read-error" or "eof", digest covers
 * every packet's caplen/len/timestamp/data, and heap_peak is the largest
 * amount of heap the library held at once while handling that file
 * (only measured when built with -fsanitize=address).
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <pcap/pcap.h>

#if defined(__has_feature)
# if __has_feature(address_sanitizer)
#  define HAVE_ASAN_HOOKS 1
# endif
#endif
#if !defined(HAVE_ASAN_HOOKS) && defined(__SANITIZE_ADDRESS__)
# define HAVE_ASAN_HOOKS 1
#endif

static size_t cur_bytes, peak_bytes;

#ifdef HAVE_ASAN_HOOKS
#include <sanitizer/allocator_interface.h>
static void on_malloc(const volatile void *ptr, size_t size)
{
	(void)ptr;
	cur_bytes += size;
	if (cur_bytes > peak_bytes)
		peak_bytes = cur_bytes;
}
static void on_free(const volatile void *ptr)
{
	if (ptr != NULL)
		cur_bytes -= __sanitizer_get_allocated_size((const void *)ptr);
}
#endif

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
	const unsigned char *c = p;
	while (n--) {
		h ^= *c++;
		h *= 0x100000001b3ULL;
	}
	return h;
}

static void replay(const char *path)
{
	char errbuf[PCAP_ERRBUF_SIZE];
	struct pcap_pkthdr *hdr;
	const u_char *data;
	uint64_t h = 0xcbf29ce484222325ULL;
	unsigned long n = 0;
	const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
	const char *result;
	size_t base;
	pcap_t *p;
	int rc;

	base = cur_bytes;
	peak_bytes = cur_bytes;
	p = pcap_open_offline_with_tstamp_precision(path,
	    PCAP_TSTAMP_PRECISION_MICRO, errbuf);
	if (p == NULL) {
		result = "open-error";
	} else {
		while ((rc = pcap_next_ex(p, &hdr, &data)) == 1) {
			uint64_t f[4];
			f[0] = hdr->caplen;
			f[1] = hdr->len;
			f[2] = (uint64_t)hdr->ts.tv_sec;
			f[3] = (uint64_t)hdr->ts.tv_usec;
			h = fnv(h, f, sizeof f);
			h = fnv(h, data, hdr->caplen);
			n++;
		}
		result = rc == -1 ? "read-error" : "eof";
		pcap_close(p);
	}
	printf("%s %s packets=%lu digest=%016llx heap_peak=%zu\n", name,
	    result, n, (unsigned long long)h, peak_bytes - base);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	int i;

#ifdef HAVE_ASAN_HOOKS
	__sanitizer_install_malloc_and_free_hooks(on_malloc, on_free);
#endif
	for (i = 1; i < argc; i++)
		replay(argv[i]);
	return 0;
}
