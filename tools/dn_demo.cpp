// Small reproduction driver for the issues we see with compression enabled.
//   dn_demo channels   : same material as mono / dual-mono, coupled and uncoupled
//   dn_demo timing     : CPU time of a loud music bed and a phone-call recording
#include "DynamicAudioNormalizer.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <ctime>

typedef std::vector<std::vector<double> > Multi;

static uint32_t g_lcg = 12345u;
static double noise() { g_lcg = g_lcg * 1103515245u + 12345u; return ((g_lcg >> 8) & 0xFFFF) / 32768.0 - 1.0; }

// music bed: verse (moderate) / chorus (loud, sustained) / break (quiet)
static std::vector<double> music(uint32_t sr, double secs, double level)
{
	std::vector<double> x(size_t(secs * sr));
	for (size_t i = 0; i < x.size(); i++)
	{
		const double t = double(i) / sr, s = fmod(t, 12.0);
		const double a = level * ((s < 5.0) ? 0.25 : ((s < 10.0) ? 0.6 : 0.04));
		const double v = a * (0.6 * sin(2 * M_PI * 98.0 * t) + 0.4 * sin(2 * M_PI * 392.0 * t) + 0.3 * noise());
		x[i] = v > 1.0 ? 1.0 : (v < -1.0 ? -1.0 : v);
	}
	return x;
}

// phone call: talk spurts and pauses
static std::vector<double> phone(uint32_t sr, double secs)
{
	std::vector<double> x(size_t(secs * sr));
	for (size_t i = 0; i < x.size(); i++)
	{
		const double t = double(i) / sr;
		const double talk = (fmod(t, 1.7) < 1.1) ? (0.12 + 0.08 * sin(2 * M_PI * 3.1 * t)) : 0.0;
		x[i] = talk * (0.7 * sin(2 * M_PI * 180.0 * t) + 0.5 * noise()) + 0.003 * noise();
	}
	return x;
}

static Multi run(const Multi &in, uint32_t sr, uint32_t frameMs, double comp, bool coupled, double *cpu)
{
	const uint32_t ch = uint32_t(in.size()); const size_t n = in[0].size(), B = 256;
	MDynamicAudioNormalizer norm(ch, sr, frameMs, 31, 0.95, 10.0, 0.0, comp, coupled, false, false, NULL);
	norm.initialize();
	Multi out(ch); std::vector<std::vector<double> > bi(ch, std::vector<double>(B)), bo(ch, std::vector<double>(B));
	std::vector<double *> pi(ch), po(ch);
	for (uint32_t c = 0; c < ch; c++) { pi[c] = bi[c].data(); po[c] = bo[c].data(); }
	const clock_t c0 = clock();
	for (size_t pos = 0; pos < n; pos += B)
	{
		const size_t len = (n - pos < B) ? (n - pos) : B; int64_t os = 0;
		for (uint32_t c = 0; c < ch; c++) memcpy(pi[c], &in[c][pos], len * sizeof(double));
		norm.process(pi.data(), po.data(), int64_t(len), os);
		for (uint32_t c = 0; c < ch; c++) out[c].insert(out[c].end(), po[c], po[c] + os);
	}
	for (;;)
	{
		int64_t os = 0; norm.flushBuffer(po.data(), int64_t(B), os);
		if (os <= 0) break;
		for (uint32_t c = 0; c < ch; c++) out[c].insert(out[c].end(), po[c], po[c] + os);
	}
	if (cpu) *cpu = double(clock() - c0) / CLOCKS_PER_SEC;
	return out;
}

static double maxdiff(const std::vector<double> &a, const std::vector<double> &b)
{
	double m = 0; for (size_t i = 0; i < a.size() && i < b.size(); i++) m = fmax(m, fabs(a[i] - b[i]));
	return m;
}

int main(int argc, char **argv)
{
	const std::string mode = (argc > 1) ? argv[1] : "channels";
	if (mode == "channels")
	{
		const uint32_t sr = 44100; std::vector<double> x = music(sr, 36.0, 0.75);
		for (double comp : { 0.0, 3.0 })
		{
			Multi mono(1, x), dual(2, x);
			Multi a = run(mono, sr, 100, comp, true, NULL), b = run(mono, sr, 100, comp, false, NULL);
			Multi c = run(dual, sr, 100, comp, true, NULL), d = run(dual, sr, 100, comp, false, NULL);
			printf("compress=%.1f  mono coupled vs mono uncoupled: %.3e   dual-mono coupled vs mono: %.3e   dual-mono uncoupled vs mono: %.3e\n",
				comp, maxdiff(a[0], b[0]), maxdiff(c[0], a[0]), maxdiff(d[1], a[0]));
		}
		return 0;
	}
	if (mode == "timing")
	{
		double cpu0, cpu1, cpu2, cpu3;
		Multi m(2, music(8000, 60.0, 1.3)); Multi p; p.push_back(phone(8000, 120.0)); p.push_back(phone(8000, 120.0));
		run(m, 8000, 20, 0.0, true, &cpu0); run(m, 8000, 20, 3.0, true, &cpu1);
		run(p, 8000, 10, 0.0, false, &cpu2); run(p, 8000, 10, 3.0, false, &cpu3);
		printf("music bed 60 s stereo 8 kHz/20 ms coupled : no compression %.3f s CPU, compress=3 %.3f s CPU\n", cpu0, cpu1);
		printf("phone call 120 s stereo 8 kHz/10 ms uncoupled: no compression %.3f s CPU, compress=3 %.3f s CPU\n", cpu2, cpu3);
		return 0;
	}
	fprintf(stderr, "usage: dn_demo channels|timing\n");
	return 2;
}
