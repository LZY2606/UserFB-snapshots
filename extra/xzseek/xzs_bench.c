// SPDX-License-Identifier: 0BSD
//
// Minimal direct liblzma streaming decoder used as the CPU baseline for
// xzseek: reads a .xz file with pread in 64 KiB chunks, decodes with
// lzma_stream_decoder(LZMA_CONCATENATED) into a 1 MiB output buffer and
// accumulates CRC32. This is the canonical streaming path that the
// sequential xzseek path is compared against.

#include <lzma.h>

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static double
cpu_now(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0)
		return -1.0;
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int
read_full(int fd, uint8_t *buf, size_t n, uint64_t pos)
{
	size_t done = 0;
	while (done < n) {
		ssize_t r = pread(fd, buf + done, n - done,
				(off_t)(pos + done));
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (r == 0)
			break;
		done += (size_t)r;
	}
	return (int)done;
}

int
main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: xzs_bench FILE\n");
		return 2;
	}

	int fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		perror("open");
		return 2;
	}

	struct stat st;
	if (fstat(fd, &st) != 0) {
		perror("fstat");
		return 2;
	}
	uint64_t file_size = (uint64_t)st.st_size;

	lzma_stream strm = LZMA_STREAM_INIT;
	lzma_ret ret = lzma_stream_decoder(&strm, UINT64_MAX,
			LZMA_CONCATENATED);
	if (ret != LZMA_OK) {
		fprintf(stderr, "lzma_stream_decoder failed: %d\n", ret);
		return 2;
	}

	static uint8_t in[64 << 10];
	static uint8_t out[1 << 20];
	uint64_t pos = 0;
	uint64_t total = 0;
	uint32_t crc = 0;
	const double t0 = cpu_now();

	for (;;) {
		if (strm.avail_in == 0 && pos < file_size) {
			size_t want = sizeof(in);
			uint64_t remain = file_size - pos;
			if ((uint64_t)want > remain)
				want = (size_t)remain;
			int n = read_full(fd, in, want, pos);
			if (n < 0) {
				perror("pread");
				return 2;
			}
			pos += (uint64_t)n;
			strm.next_in = in;
			strm.avail_in = (size_t)n;
		}

		strm.next_out = out;
		strm.avail_out = sizeof(out);
		lzma_action action = pos >= file_size && strm.avail_in == 0
				? LZMA_FINISH : LZMA_RUN;
		ret = lzma_code(&strm, action);

		size_t produced = sizeof(out) - strm.avail_out;
		if (produced > 0) {
			crc = lzma_crc32(out, produced, crc);
			total += produced;
		}

		if (ret == LZMA_STREAM_END)
			break;
		if (ret != LZMA_OK) {
			fprintf(stderr, "lzma_code failed: %d\n", ret);
			lzma_end(&strm);
			close(fd);
			return 1;
		}
	}

	lzma_end(&strm);
	close(fd);
	const double cpu = cpu_now() - t0;
	printf("BENCH total=%llu crc=%08x cpu=%.4f\n",
			(unsigned long long)total, crc, cpu);
	return 0;
}
