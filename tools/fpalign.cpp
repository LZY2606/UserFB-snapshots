// fpalign: align pairs of stored Chromaprint fingerprints and print the
// matching segments. Fingerprints are read from text files holding the
// compressed base64 form (the FINGERPRINT= line written by fpcalc, or the
// bare string).
//
// usage: fpalign [--repeat N] [--quiet] A.fp B.fp [A2.fp B2.fp ...]

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <chrono>

#include "chromaprint.h"
#include "fingerprint_matcher.h"
#include "fingerprinter_configuration.h"

using namespace chromaprint;

static bool ReadFingerprint(const char *path, std::vector<uint32_t> &fp, int &algorithm)
{
	std::ifstream in(path);
	if (!in) {
		fprintf(stderr, "fpalign: cannot open %s\n", path);
		return false;
	}
	std::string line, encoded;
	while (std::getline(in, line)) {
		if (line.compare(0, 12, "FINGERPRINT=") == 0) {
			encoded = line.substr(12);
			break;
		}
		if (encoded.empty() && !line.empty() && line.find('=') == std::string::npos) {
			encoded = line;
		}
	}
	while (!encoded.empty() && (encoded.back() == '\r' || encoded.back() == ' ')) {
		encoded.pop_back();
	}
	if (encoded.empty()) {
		fprintf(stderr, "fpalign: no fingerprint in %s\n", path);
		return false;
	}
	uint32_t *data = nullptr;
	int size = 0;
	if (!chromaprint_decode_fingerprint(encoded.c_str(), int(encoded.size()), &data, &size, &algorithm, 1)) {
		fprintf(stderr, "fpalign: cannot decode %s\n", path);
		return false;
	}
	fp.assign(data, data + size);
	chromaprint_dealloc(data);
	return true;
}

int main(int argc, char **argv)
{
	int repeat = 1;
	bool quiet = false;
	std::vector<const char *> files;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--repeat") && i + 1 < argc) {
			repeat = atoi(argv[++i]);
		} else if (!strcmp(argv[i], "--quiet")) {
			quiet = true;
		} else {
			files.push_back(argv[i]);
		}
	}
	if (files.empty() || files.size() % 2 != 0 || repeat < 1) {
		fprintf(stderr, "usage: fpalign [--repeat N] [--quiet] A.fp B.fp [A2.fp B2.fp ...]\n");
		return 2;
	}

	double total = 0.0;
	for (size_t p = 0; p < files.size(); p += 2) {
		std::vector<uint32_t> fp1, fp2;
		int alg1 = 0, alg2 = 0;
		if (!ReadFingerprint(files[p], fp1, alg1) || !ReadFingerprint(files[p + 1], fp2, alg2)) {
			return 1;
		}
		FingerprintMatcher matcher(CreateFingerprinterConfiguration(alg1));
		bool ok = false;
		const auto t0 = std::chrono::steady_clock::now();
		for (int r = 0; r < repeat; r++) {
			srand(20101);
			ok = matcher.Match(fp1, fp2);
		}
		const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		total += dt;

		printf("pair %s %s items=%zu,%zu ok=%d segments=%zu\n", files[p], files[p + 1], fp1.size(), fp2.size(), int(ok), matcher.segments().size());
		for (const auto &s : matcher.segments()) {
			printf("  seg pos1=%zu pos2=%zu len=%zu t1=%.3f t2=%.3f dur=%.3f score=%.17g left=%.17g right=%.17g\n",
				s.pos1, s.pos2, s.duration,
				matcher.GetHashTime(s.pos1), matcher.GetHashTime(s.pos2), matcher.GetHashDuration(s.duration),
				s.score, s.left_score, s.right_score);
		}
		if (!quiet) {
			fprintf(stderr, "pair %zu: %.3f ms per alignment\n", p / 2, dt * 1000.0 / repeat);
		}
	}
	if (!quiet) {
		fprintf(stderr, "total alignment time: %.3f s\n", total);
	}
	return 0;
}
