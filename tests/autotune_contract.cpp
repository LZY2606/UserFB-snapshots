// Contract tests for the monophonic auto-tune path added to SignalsmithStretch.
// Everything below goes through the public process()/seek()/reset() API; output
// pitch is measured independently in the time domain (DFT peak scan), never read
// back from the internal tracker.
#include "task_support/check.h"
#include "signalsmith-stretch.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

using Stretch = signalsmith::stretch::SignalsmithStretch<float>;
constexpr double SR = 48000.0;
constexpr int BLOCK = 2048, INTERVAL = 256;
constexpr double PI = 3.14159265358979323846;

struct Decision {
	long long center;
	bool voiced;
	float freq;
	int midi;
	float multiplier;
};

static double midiFreq(int midi, double concertA = 440.0) {
	return concertA*std::pow(2.0, (midi - 69)/12.0);
}
static double centsBetween(double a, double b) {
	return 1200.0*std::log2(a/b);
}

// Phase-continuous harmonic tone: fundamental + 2nd/3rd harmonic.
static void harmonicTone(std::vector<float>& dst, double f0, double a1, double a2, double a3) {
	double phase = 0;
	for (size_t i = 0; i < dst.size(); ++i) {
		double f = f0;
		phase += 2*PI*f/SR;
		dst[i] = float(a1*std::sin(phase) + a2*std::sin(2*phase) + a3*std::sin(3*phase));
	}
}

// Independent time-domain pitch estimate: fine DFT peak scan around `expect`.
static double measurePeak(const std::vector<float>& x, double expect, int i0, int i1,
                          double step = 0.05, int halfRange = 120) {
	double bestEnergy = -1, bestFreq = expect;
	for (int k = -halfRange; k <= halfRange; ++k) {
		double f = expect + k*step, re = 0, im = 0;
		for (int n = i0; n < i1; ++n) {
			double p = 2*PI*f*n/SR;
			re += x[n]*std::cos(p);
			im += x[n]*std::sin(p);
		}
		double e = re*re + im*im;
		if (e > bestEnergy) { bestEnergy = e; bestFreq = f; }
	}
	return bestFreq;
}

struct Engine {
	Stretch stretch;
	std::vector<Decision> decisions;
	int channels;

	Engine(int nChannels, int split) : stretch(42), channels(nChannels) {
		stretch.configure(nChannels, BLOCK, INTERVAL, split != 0);
		stretch.reset();
		stretch.setAutoTuneCallback([this](const Stretch::AutoTuneDecision& d) {
			decisions.push_back({d.windowCenter, d.voiced, d.detectedFreq, d.targetMidi, d.multiplier});
		});
	}
	void enable(unsigned pc, double concertA = 440.0) {
		bool ok = stretch.setAutoTune(SR, pc, concertA);
		if (!ok) std::fprintf(stderr, "setAutoTune rejected valid args\n");
	}
	// Feeds equal-length in/out through the public process() in the given chunk size.
	void process(int chunk, const std::vector<float>& inL,
	             const std::vector<float>* inR, std::vector<float>& outL,
	             std::vector<float>* outR) {
		int n = int(inL.size());
		for (int i = 0; i < n;) {
			int c = std::min(chunk, n - i);
			const float* in[2] = { inL.data() + i, inR ? inR->data() + i : nullptr };
			float* out[2] = { outL.data() + i, outR ? outR->data() + i : nullptr };
			stretch.process(in, c, out, c);
			i += c;
		}
	}
	int firstVoicedMidi() const {
		for (auto& d : decisions) if (d.voiced) return d.midi;
		return -2;
	}
};

static std::vector<float> zeros(size_t n) { return std::vector<float>(n, 0.f); }

// ---------------------------------------------------------------------------
// TRACKING
// ---------------------------------------------------------------------------

int tracking_argument_validation() {
	Stretch s(1);
	s.configure(2, BLOCK, INTERVAL);
	// Every invalid call must fail and leave auto-tune disabled/unchanged.
	TASK_CHECK(!s.setAutoTune(44100, 0xFFF));
	TASK_CHECK(!s.setAutoTune(48000, 0u));                 // empty pitch class set
	TASK_CHECK(!s.setAutoTune(48000, 0x1000u));            // bit above the low 12
	TASK_CHECK(!s.setAutoTune(48000, 0xFFFFu & ~0xFFFu));  // high bits set
	TASK_CHECK(!s.setAutoTune(48000, 0xFFF, 399.999));     // concert A too low
	TASK_CHECK(!s.setAutoTune(48000, 0xFFF, 480.001));     // concert A too high
	TASK_CHECK(!s.setAutoTune(std::nan(""), 0xFFF));       // non-finite rate
	TASK_CHECK(!s.setAutoTune(48000, 0xFFF, std::nan("")));// non-finite concert A
	TASK_CHECK(!s.autoTuneEnabled());

	Stretch mono(1);
	mono.configure(1, BLOCK, INTERVAL);
	TASK_CHECK(mono.setAutoTune(48000, 0xFFF, 400.0));    // boundary concert A accepted
	TASK_CHECK(mono.autoTuneEnabled());
	// An invalid call after a valid one must not disturb the working configuration.
	TASK_CHECK(!mono.setAutoTune(48000, 0u, 500.0));
	TASK_CHECK(mono.autoTuneEnabled());
	mono.disableAutoTune();
	TASK_CHECK(!mono.autoTuneEnabled());
	return 0;
}

int tracking_scale_and_hysteresis() {
	const int n = int(2*SR);
	constexpr unsigned CHROMATIC = 0xFFFu;

	// First voiced note: nearest allowed pitch. Around the A3/A#3 boundary a
	// pitch just below the log midpoint picks the lower note (57), just above the
	// upper note (58); the selection uses a strict comparison so an exact
	// equidistant tie also keeps the lower note.
	{
		double f57 = midiFreq(57), f58 = midiFreq(58);
		double mid = std::sqrt(f57*f58);
		for (int side = -1; side <= 1; side += 2) {
			Engine e(1, 0);
			e.enable(CHROMATIC);
			auto in = zeros(n), out = zeros(n);
			harmonicTone(in, mid*std::pow(2.0, side*3.0/1200.0), 0.04, 0.4, 0.3);
			e.process(257, in, nullptr, out, nullptr);
			TASK_CHECK(e.firstVoicedMidi() == (side < 0 ? 57 : 58));
		}
	}

	// Vibrato (+/-40 cents around A3) must never make the held target jump.
	{
		Engine e(1, 0);
		e.enable(CHROMATIC);
		auto in = zeros(n), out = zeros(n);
		double phase = 0;
		for (int i = 0; i < n; ++i) {
			double cents = 40*std::sin(2*PI*5*i/SR);
			double f = 220*std::pow(2, cents/1200);
			phase += 2*PI*f/SR;
			in[i] = 0.3f*std::sin(phase);
		}
		e.process(257, in, nullptr, out, nullptr);
		int held = -1, switches = 0;
		for (auto& d : e.decisions) {
			if (!d.voiced) continue;
			if (held >= 0 && d.midi != held) ++switches;
			held = d.midi;
		}
		TASK_CHECK(held == 57);
		TASK_CHECK(switches == 0);
	}

	// Hysteresis band: after locking A3, a short gap keeps the note, a constant
	// pitch inside the (midpoint - 20c) band is retained, one beyond it switches.
	auto twoPart = [&](double secondF0) {
		Engine e(1, 0);
		e.enable(CHROMATIC);
		auto in = zeros(n), out = zeros(n);
		harmonicTone(in, 220.0, 0.3, 0, 0);                     // lock A3
		std::fill(in.begin() + 36000, in.begin() + 39000, 0.f); // 3000-sample gap
		double phase = 2*PI*220*39000/SR;
		for (int i = 39000; i < n; ++i) {                       // second constant note
			phase += 2*PI*secondF0/SR;
			in[i] = 0.3f*std::sin(phase);
		}
		e.process(257, in, nullptr, out, nullptr);
		int m = -1;
		// Read the stabilized target after the onset window has fully passed.
		for (auto& d : e.decisions) if (d.voiced && d.center > 43096) { m = d.midi; break; }
		return m;
	};
	TASK_CHECK(twoPart(212.5) == 57);  // inside downward hysteresis band -> retained
	TASK_CHECK(twoPart(209.0) == 56);  // past midpoint-20c -> G#3
	return 0;
}

int tracking_octave_ambiguity() {
	const int n = int(2*SR);
	struct Sig { double f0; double a1, a2, a3; const char* name; };
	Sig sigs[] = {
		{110.0, 0.30, 0.0, 0.0, "sine 110"},
		{220.0, 0.30, 0.0, 0.0, "sine 220"},
		{440.0, 0.30, 0.0, 0.0, "sine 440"},
		{880.0, 0.30, 0.0, 0.0, "sine 880"},
		{220.0, 0.04, 0.4, 0.3, "weak fundamental 220"},
		{220.0, 0.00, 0.4, 0.3, "missing fundamental 220"},
		{110.0, 0.04, 0.4, 0.3, "weak fundamental 110"},
		{110.0, 0.00, 0.4, 0.3, "missing fundamental 110"},
		{440.0, 0.00, 0.4, 0.3, "missing fundamental 440"},
	};
	for (auto& sig : sigs) {
		Engine e(2, 0);
		e.enable(0xFFF);
		auto l = zeros(n), r = zeros(n), ol = zeros(n), orr = zeros(n);
		harmonicTone(l, sig.f0, sig.a1, sig.a2, sig.a3);
		for (int i = 0; i < n; ++i) r[i] = -l[i];
		e.process(257, l, &r, ol, &orr);

		int checked = 0;
		for (auto& d : e.decisions) {
			if (d.center < 8192) continue;                 // after warm-up
			TASK_CHECK(d.voiced);                          // stable segment stays voiced
			double err = std::fabs(centsBetween(d.freq, sig.f0));
			TASK_CHECK(err <= 10.0);                       // <= 10 cents, no octave error
			++checked;
		}
		TASK_CHECK(checked > 100);
	}
	return 0;
}

int tracking_silence_and_noise_release() {
	const int n = int(2*SR);

	// Digital silence and fixed-seed white noise are never voiced.
	{
		Engine e(2, 0);
		e.enable(0xFFF);
		auto l = zeros(n), r = zeros(n), ol = zeros(n), orr = zeros(n);
		e.process(257, l, &r, ol, &orr);
		for (auto& d : e.decisions) {
			TASK_CHECK(!d.voiced);
			TASK_CHECK(d.midi == -1);
			TASK_CHECK(d.multiplier == 1.f);
		}
	}
	{
		Engine e(2, 0);
		e.enable(0xFFF);
		auto l = zeros(n), r = zeros(n), ol = zeros(n), orr = zeros(n);
		std::mt19937 rng(1234567);
		std::uniform_real_distribution<float> dist(-1.f, 1.f);
		for (int i = 0; i < n; ++i) { l[i] = dist(rng); r[i] = -l[i]; }
		e.process(31, l, &r, ol, &orr);
		for (auto& d : e.decisions) TASK_CHECK(!d.voiced);
	}

	// A phrase, then >=4096 silence, then a new phrase: the old note is released
	// (target -1) and the new phrase is acquired fresh, not inherited.
	{
		Engine e(1, 0);
		e.enable(0xFFF);
		auto in = zeros(n), out = zeros(n);
		harmonicTone(in, 220.0, 0.3, 0, 0);                       // A3 = 57
		std::fill(in.begin() + 30000, in.begin() + 36000, 0.f);  // 6000 silence
		double phase = 2*PI*220*36000/SR;
		for (int i = 36000; i < n; ++i) {                         // G#3 = 56
			phase += 2*PI*207.65/SR;
			in[i] = 0.3f*std::sin(phase);
		}
		e.process(257, in, nullptr, out, nullptr);

		bool sawRelease = false;
		for (auto& d : e.decisions) {
			if (d.center >= 30000 + 4096 && d.center < 36000 && !d.voiced) {
				sawRelease = true;
				TASK_CHECK(d.midi == -1);
				TASK_CHECK(d.multiplier == 1.f);
			}
		}
		TASK_CHECK(sawRelease);
		int nextMidi = -1;
		for (auto& d : e.decisions) if (d.voiced && d.center > 40000) { nextMidi = d.midi; break; }
		TASK_CHECK(nextMidi == 56);  // fresh nearest note, not the previous 57
	}

	// A gap shorter than 4096 samples retains the note across the gap.
	{
		Engine e(1, 0);
		e.enable(0xFFF);
		auto in = zeros(n), out = zeros(n);
		harmonicTone(in, 220.0, 0.3, 0, 0);
		std::fill(in.begin() + 30000, in.begin() + 33000, 0.f);  // 3000 silence
		double phase = 2*PI*220*33000/SR;
		for (int i = 33000; i < n; ++i) { phase += 2*PI*212.5/SR; in[i] = 0.3f*std::sin(phase); }
		e.process(257, in, nullptr, out, nullptr);
		int m = -1;
		for (auto& d : e.decisions) if (d.voiced && d.center > 36000) { m = d.midi; break; }
		TASK_CHECK(m == 57);
	}
	return 0;
}

// ---------------------------------------------------------------------------
// ALIGNMENT
// ---------------------------------------------------------------------------

int alignment_chunk_invariance() {
	const int n = int(2*SR);
	auto l = zeros(n), r = zeros(n);
	harmonicTone(l, 233.0, 0.04, 0.4, 0.3);
	for (int i = 0; i < n; ++i) r[i] = -l[i];

	for (int split = 0; split < 2; ++split) {
		Engine whole(split == 0 ? 2 : 2, split); whole.enable(0xFFF);
		Engine e257(2, split); e257.enable(0xFFF);
		Engine e31(2, split);  e31.enable(0xFFF);
		Engine e1(2, split);   e1.enable(0xFFF);
		auto wl = zeros(n), wr = zeros(n);
		auto a = zeros(n), ar = zeros(n), b = zeros(n), br = zeros(n), c = zeros(n), cr = zeros(n);
		whole.process(n, l, &r, wl, &wr);
		e257.process(257, l, &r, a, &ar);
		e31.process(31, l, &r, b, &br);
		e1.process(1, l, &r, c, &cr);

		// Identical decision sequences regardless of host chunking.
		TASK_CHECK(whole.decisions.size() == e257.decisions.size());
		TASK_CHECK(whole.decisions.size() == e31.decisions.size());
		TASK_CHECK(whole.decisions.size() == e1.decisions.size());
		for (size_t i = 0; i < whole.decisions.size(); ++i) {
			for (auto* eng : { &e257.decisions, &e31.decisions, &e1.decisions }) {
				TASK_CHECK(whole.decisions[i].center == (*eng)[i].center);
				TASK_CHECK(whole.decisions[i].voiced == (*eng)[i].voiced);
				TASK_CHECK(whole.decisions[i].midi == (*eng)[i].midi);
				TASK_CHECK(std::fabs(whole.decisions[i].multiplier - (*eng)[i].multiplier) < 1e-9f);
				TASK_CHECK(std::fabs(whole.decisions[i].freq - (*eng)[i].freq) < 1e-6f);
			}
		}
		// Identical PCM (well inside the 2e-5 budget).
		double maxDiff = 0;
		for (int i = 0; i < n; ++i) {
			maxDiff = std::max(maxDiff, double(std::fabs(wl[i] - a[i])));
			maxDiff = std::max(maxDiff, double(std::fabs(wl[i] - b[i])));
			maxDiff = std::max(maxDiff, double(std::fabs(wl[i] - c[i])));
		}
		TASK_CHECK(maxDiff <= 2e-5);
	}
	return 0;
}

int alignment_split_computation() {
	const int n = int(2*SR);
	auto l = zeros(n), r = zeros(n);
	harmonicTone(l, 174.0, 0.04, 0.4, 0.3);
	for (int i = 0; i < n; ++i) r[i] = -l[i];

	Engine e0(2, 0); e0.enable(0xFFF);
	Engine e1(2, 1); e1.enable(0xFFF);
	auto a = zeros(n), ar = zeros(n), b = zeros(n), br = zeros(n);
	e0.process(257, l, &r, a, &ar);
	e1.process(31, l, &r, b, &br);

	// Same analysis-window decisions (split only changes when the work runs).
	TASK_CHECK(e0.decisions.size() == e1.decisions.size());
	for (size_t i = 0; i < e0.decisions.size(); ++i) {
		TASK_CHECK(e0.decisions[i].center == e1.decisions[i].center);
		TASK_CHECK(e0.decisions[i].voiced == e1.decisions[i].voiced);
		TASK_CHECK(e0.decisions[i].midi == e1.decisions[i].midi);
	}

	// split mode adds exactly one interval of output latency, no input latency.
	int lat0 = e0.stretch.inputLatency() + e0.stretch.outputLatency();
	int lat1 = e1.stretch.inputLatency() + e1.stretch.outputLatency();
	TASK_CHECK(e0.stretch.inputLatency() == e1.stretch.inputLatency());
	TASK_CHECK(e1.stretch.outputLatency() - e0.stretch.outputLatency() == INTERVAL);

	// After removing each mode's own reported latency the PCM is identical.
	int delta = lat1 - lat0;
	double maxDiff = 0;
	for (int i = 4096; i + delta < n - 4096; ++i)
		maxDiff = std::max(maxDiff, double(std::fabs(a[i] - b[i + delta])));
	TASK_CHECK(maxDiff <= 2e-5);
	return 0;
}

int alignment_stereo_negative_phase() {
	const int n = int(2*SR);
	auto l = zeros(n), r = zeros(n);
	harmonicTone(l, 261.0, 0.04, 0.4, 0.3);
	for (int i = 0; i < n; ++i) r[i] = -l[i];

	Engine e(2, 0);
	e.enable(0xFFF);
	auto ol = zeros(n), orr = zeros(n);
	e.process(257, l, &r, ol, &orr);

	// Tracking succeeds and a single shared multiplier is used on both channels.
	TASK_CHECK(e.firstVoicedMidi() >= 0);

	// The output keeps the L = -R relationship (never derived by averaging inputs).
	double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0, maxAnti = 0;
	const int i0 = 24000, i1 = 40000, cnt = i1 - i0;
	for (int i = i0; i < i1; ++i) {
		double x = ol[i], y = orr[i];
		sx += x; sy += y; sxx += x*x; syy += y*y; sxy += x*y;
		maxAnti = std::max(maxAnti, double(std::fabs(x + y)));
	}
	double corr = (sxy - sx*sy/cnt)/std::sqrt((sxx - sx*sx/cnt)*(syy - sy*sy/cnt));
	TASK_CHECK(corr < -0.999);
	TASK_CHECK(maxAnti < 2e-4);
	return 0;
}

int alignment_seek_and_reset_clear_state() {
	const int n = int(2*SR);

	// Lock A3, seek (pre-roll keeps the vocoder primed), then play G#3: the note
	// must be acquired fresh, without hysteresis from the pre-seek phrase.
	{
		Engine e(2, 0);
		e.enable(0xFFF);
		auto preL = zeros(n), preR = zeros(n);
		harmonicTone(preL, 220.0, 0.3, 0, 0);
		for (int i = 0; i < n; ++i) preR[i] = -preL[i];
		auto discardL = zeros(n), discardR = zeros(n);
		e.process(257, preL, &preR, discardL, &discardR);

		auto postL = zeros(n), postR = zeros(n);
		harmonicTone(postL, 207.65, 0.3, 0, 0);
		for (int i = 0; i < n; ++i) postR[i] = -postL[i];
		const float* seekIn[2] = { preL.data(), preR.data() };
		e.stretch.seek(seekIn, e.stretch.seekLength(), 1.0);
		e.decisions.clear();

		auto ol = zeros(n), orr = zeros(n);
		e.process(257, postL, &postR, ol, &orr);
		TASK_CHECK(e.firstVoicedMidi() == 56);  // fresh nearest, not retained 57
		// Window indices are relative to the new input segment after the seek.
		TASK_CHECK(!e.decisions.empty());
		TASK_CHECK(e.decisions.front().center < 0);
	}

	// reset() likewise drops the held note and restarts the tracking history.
	{
		Engine e(1, 0);
		e.enable(0xFFF);
		auto in = zeros(n), out = zeros(n);
		harmonicTone(in, 220.0, 0.3, 0, 0);
		e.process(257, in, nullptr, out, nullptr);
		TASK_CHECK(e.firstVoicedMidi() == 57);
		e.stretch.reset();
		e.decisions.clear();
		harmonicTone(in, 207.65, 0.3, 0, 0);
		e.process(257, in, nullptr, out, nullptr);
		TASK_CHECK(e.firstVoicedMidi() == 56);
	}

	// A fresh configure() also clears the note/tracking history while staying in
	// auto-tune mode; the next note is acquired without hysteresis from the old one.
	{
		Engine e(1, 0);
		e.enable(0xFFF);
		auto in = zeros(n), out = zeros(n);
		harmonicTone(in, 220.0, 0.3, 0, 0);
		e.process(257, in, nullptr, out, nullptr);
		TASK_CHECK(e.firstVoicedMidi() == 57);
		e.stretch.configure(1, BLOCK, INTERVAL);
		TASK_CHECK(e.stretch.autoTuneEnabled());
		e.decisions.clear();
		harmonicTone(in, 207.65, 0.3, 0, 0);
		e.process(257, in, nullptr, out, nullptr);
		TASK_CHECK(e.firstVoicedMidi() == 56);
	}
	return 0;
}

// ---------------------------------------------------------------------------
// RENDER
// ---------------------------------------------------------------------------

int render_pitch_on_target() {
	const int n = int(2*SR);
	const int i0 = 24000, i1 = 40000;

	// Off-note harmonic signal with a weak fundamental: measure the strong 2nd
	// output harmonic against the snapped target's 2nd harmonic.
	{
		Engine e(2, 0);
		e.enable(0xFFF);
		auto l = zeros(n), r = zeros(n), ol = zeros(n), orr = zeros(n);
		harmonicTone(l, 233.0, 0.04, 0.4, 0.3);
		for (int i = 0; i < n; ++i) r[i] = -l[i];
		e.process(257, l, &r, ol, &orr);
		int midi = -1;
		for (auto& d : e.decisions) if (d.voiced && d.center > 30000) { midi = d.midi; break; }
		TASK_CHECK(midi >= 0);
		double got = measurePeak(ol, 2*midiFreq(midi), i0, i1);
		TASK_CHECK(std::fabs(centsBetween(got, 2*midiFreq(midi))) <= 10.0);
	}

	// Pure sine with a small (~15 cent) correction, measured at the output line.
	{
		Engine e(1, 0);
		e.enable(0xFFF);
		auto in = zeros(n), out = zeros(n);
		double f0 = 220*std::pow(2, -15.0/1200.0);
		harmonicTone(in, f0, 0.3, 0, 0);
		e.process(257, in, nullptr, out, nullptr);
		int midi = -1;
		for (auto& d : e.decisions) if (d.voiced && d.center > 30000) { midi = d.midi; break; }
		TASK_CHECK(midi == 57);
		double got = measurePeak(out, midiFreq(57), i0, i1);
		TASK_CHECK(std::fabs(centsBetween(got, midiFreq(57))) <= 10.0);
	}

	// Missing-fundamental signal rendered with an actual non-unit multiplier.
	{
		Engine e(2, 1);  // also exercise split computation through process()
		e.enable(0xFFF);
		auto l = zeros(n), r = zeros(n), ol = zeros(n), orr = zeros(n);
		harmonicTone(l, 205.0, 0.0, 0.4, 0.3);
		for (int i = 0; i < n; ++i) r[i] = -l[i];
		e.process(257, l, &r, ol, &orr);
		int midi = -1;
		float sawMul = 1.f;
		for (auto& d : e.decisions) if (d.voiced && d.center > 30000) { midi = d.midi; sawMul = d.multiplier; break; }
		TASK_CHECK(midi >= 0);
		TASK_CHECK(std::fabs(sawMul - 1.f) > 1e-3f);
		double got = measurePeak(ol, 2*midiFreq(midi), i0, i1);
		TASK_CHECK(std::fabs(centsBetween(got, 2*midiFreq(midi))) <= 10.0);
	}
	return 0;
}

int render_manual_mode_parity() {
	const int n = int(2*SR);
	auto l = zeros(n), r = zeros(n);
	harmonicTone(l, 223.5, 0.3, 0, 0);
	for (int i = 0; i < n; ++i) r[i] = -l[i];

	auto runManual = [&](bool touchedAuto) {
		Stretch s(7);
		s.configure(2, BLOCK, INTERVAL);
		s.reset();
		if (touchedAuto) { s.setAutoTune(SR, 0xFFF); s.disableAutoTune(); }
		s.setTransposeFactor(1.0);
		auto ol = zeros(n), orr = zeros(n);
		for (int i = 0; i < n;) {
			int c = std::min(31, n - i);
			const float* in[2] = { l.data() + i, r.data() + i };
			float* out[2] = { ol.data() + i, orr.data() + i };
			s.process(in, c, out, c);
			i += c;
		}
		return ol;
	};
	auto pristine = runManual(false);
	auto toggled = runManual(true);
	double maxDiff = 0;
	for (int i = 0; i < n; ++i) maxDiff = std::max(maxDiff, double(std::fabs(pristine[i] - toggled[i])));
	TASK_CHECK(maxDiff == 0.0);  // disabled auto-tune is the original path, bit for bit

	// Manual transposition still works after disabling auto-tune, and emits no
	// analysis decisions.
	{
		Stretch s(7);
		s.configure(2, BLOCK, INTERVAL);
		s.reset();
		int decisions = 0;
		s.setAutoTuneCallback([&](const Stretch::AutoTuneDecision&) { ++decisions; });
		s.setAutoTune(SR, 0xFFF);
		s.disableAutoTune();
		s.setTransposeFactor(1.1);
		auto ol = zeros(n), orr = zeros(n);
		for (int i = 0; i < n;) {
			int c = std::min(257, n - i);
			const float* in[2] = { l.data() + i, r.data() + i };
			float* out[2] = { ol.data() + i, orr.data() + i };
			s.process(in, c, out, c);
			i += c;
		}
		TASK_CHECK(decisions == 0);
		double got = measurePeak(ol, 223.5*1.1, 24000, 40000);
		TASK_CHECK(std::fabs(centsBetween(got, 223.5*1.1)) <= 20.0);
	}
	return 0;
}

int render_latency_unchanged() {
	// Auto-tune must not add any latency beyond the STFT's reported values.
	for (int split = 0; split < 2; ++split) {
		Stretch plain(1);
		plain.configure(2, BLOCK, INTERVAL, split != 0);
		Stretch autoT(2);
		autoT.configure(2, BLOCK, INTERVAL, split != 0);
		autoT.setAutoTune(SR, 0xFFF);
		TASK_CHECK(autoT.inputLatency() == plain.inputLatency());
		TASK_CHECK(autoT.outputLatency() == plain.outputLatency());
		TASK_CHECK(autoT.inputLatency() == BLOCK/2);
		TASK_CHECK(autoT.outputLatency() == BLOCK/2 + (split ? INTERVAL : 0));
	}
	return 0;
}

} // namespace

const struct task_case task_cases[] = {
	{"tracking", "argument_validation",       tracking_argument_validation},
	{"tracking", "scale_and_hysteresis",      tracking_scale_and_hysteresis},
	{"tracking", "octave_ambiguity",          tracking_octave_ambiguity},
	{"tracking", "silence_and_noise_release", tracking_silence_and_noise_release},
	{"alignment", "chunk_invariance",         alignment_chunk_invariance},
	{"alignment", "split_computation",        alignment_split_computation},
	{"alignment", "stereo_negative_phase",    alignment_stereo_negative_phase},
	{"alignment", "seek_and_reset_clear_state", alignment_seek_and_reset_clear_state},
	{"render", "pitch_on_target",             render_pitch_on_target},
	{"render", "manual_mode_parity",          render_manual_mode_parity},
	{"render", "latency_unchanged",           render_latency_unchanged},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
