// Contract tests for the monophonic auto-tune extension to Signalsmith Stretch.
// Registered through task_support/check.h in three groups: tracking, alignment, render.
// All audio is exercised through the public process() entry point; output pitch is
// measured here with the test's own DFT, never with the internal detected frequency.
#include "signalsmith-stretch.h"
#include "../task_support/check.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

using Stretch = signalsmith::stretch::SignalsmithStretch<float>;
using Decision = Stretch::AutoTuneDecision;

constexpr double kSr = 48000.0;
constexpr int kBlock = 2048, kHop = 256;
constexpr unsigned kChromatic = 0xFFFu; // all 12 pitch classes

struct Signal {
	int channels = 1;
	std::vector<std::vector<float>> ch;
	int samples() const { return ch.empty() ? 0 : (int)ch[0].size(); }
};

static Signal makeTone(double f, int n, int channels, double a1, double a2, double a3) {
	Signal s; s.channels = channels; s.ch.assign(channels, std::vector<float>(n, 0.f));
	for (int i = 0; i < n; ++i) {
		double t = i/kSr;
		float v = float(a1*std::sin(2*M_PI*f*t) + a2*std::sin(2*M_PI*2*f*t) + a3*std::sin(2*M_PI*3*f*t));
		for (int c = 0; c < channels; ++c) s.ch[c][i] = (c == 1) ? -v : v;
	}
	return s;
}

static Signal makeGlide(double f0, double f1, int n) {
	Signal s; s.channels = 1; s.ch.resize(1, std::vector<float>(n));
	double phase = 0;
	for (int i = 0; i < n; ++i) {
		double t = i/kSr;
		// hold the start note for 0.6 s, then glide to the end note over 0.4 s
		double f = (t <= 0.6) ? f0 : f0 + (f1 - f0)*((t - 0.6)/0.4);
		phase += 2*M_PI*f/kSr;
		s.ch[0][i] = float(0.3*std::sin(phase));
	}
	return s;
}

static Signal makeNoise(int n, unsigned seed, double amp) {
	Signal s; s.channels = 1; s.ch.resize(1, std::vector<float>(n));
	std::minstd_rand rng(seed);
	std::uniform_real_distribution<float> dist(-1.f, 1.f);
	for (auto &v : s.ch[0]) v = dist(rng)*float(amp);
	return s;
}

struct RunResult {
	std::vector<Decision> decisions;
	std::vector<std::vector<float>> out;
	int inputLatency = 0, outputLatency = 0;
};

// Feeds the whole signal through the public process() in the given host chunk size.
static RunResult runProcess(const Signal &in, int chunk, bool split, unsigned pitchClasses,
		double concertA = 440.0, Stretch *reuse = nullptr) {
	Stretch owned(42);
	Stretch &s = reuse ? *reuse : owned;
	s.configure(in.channels, kBlock, kHop, split);
	s.reset();
	if (!s.setAutoTune(kSr, pitchClasses, concertA)) std::abort();

	RunResult r;
	const int n = in.samples();
	r.out.assign(in.channels, std::vector<float>(n, 0.f));
	s.setAutoTuneCallback([&](const Decision &d) { r.decisions.push_back(d); });

	for (int i = 0; i < n;) {
		int c = std::min(chunk, n - i);
		std::vector<const float *> inPtr(in.channels);
		std::vector<float *> outPtr(in.channels);
		for (int ch = 0; ch < in.channels; ++ch) {
			inPtr[ch] = in.ch[ch].data() + i;
			outPtr[ch] = r.out[ch].data() + i;
		}
		s.process(inPtr.data(), c, outPtr.data(), c);
		i += c;
	}
	r.inputLatency = s.inputLatency();
	r.outputLatency = s.outputLatency();
	return r;
}

static bool sameDecision(const Decision &a, const Decision &b) {
	return a.inputSample == b.inputSample && a.voiced == b.voiced && a.targetMidi == b.targetMidi
		&& std::abs(a.detectedFreq - b.detectedFreq) <= 1e-12
		&& std::abs(a.multiplier - b.multiplier) <= 1e-12;
}

static double midiFreq(int midi, double concertA) {
	return concertA*std::pow(2.0, (midi - 69)/12.0);
}
static double cents(double f, double ref) { return 1200.0*std::log2(f/ref); }

// Test-owned time-domain DFT peak search around an expected frequency.
static double dftPeak(const std::vector<float> &x, double centre, int lo, int hi) {
	double best = 0, answer = centre;
	for (int k = -80; k <= 80; ++k) {
		double f = centre + k*0.1, re = 0, im = 0;
		for (int n = lo; n < hi && n < (int)x.size(); ++n) {
			double p = 2*M_PI*f*n/kSr;
			re += x[n]*std::cos(p);
			im += x[n]*std::sin(p);
		}
		double e = re*re + im*im;
		if (e > best) { best = e; answer = f; }
	}
	return answer;
}

// Measured output pitch, using whichever of the fundamental or 2nd harmonic is stronger.
static double measurePitch(const std::vector<float> &x, double targetFreq, int lo = 20000, int hi = 32000) {
	auto energy = [&](double f) {
		double re = 0, im = 0;
		for (int n = lo; n < hi; ++n) {
			double p = 2*M_PI*f*n/kSr;
			re += x[n]*std::cos(p);
			im += x[n]*std::sin(p);
		}
		return re*re + im*im;
	};
	double f1 = dftPeak(x, targetFreq, lo, hi);
	double f2 = dftPeak(x, 2*targetFreq, lo, hi)/2.0;
	return energy(targetFreq) >= energy(2*targetFreq) ? f1 : f2;
}

static int steadyTarget(const std::vector<Decision> &d) {
	for (const auto &x : d) if (x.inputSample >= 16000 && x.voiced) return x.targetMidi;
	return -1;
}

// ---------------------------------------------------------------------------
// tracking group
// ---------------------------------------------------------------------------

static int tracking_api_validation() {
	Stretch s(7);
	s.configure(1, kBlock, kHop);
	TASK_CHECK(!s.autoTuneActive());
	TASK_CHECK(!s.setAutoTune(44100.0, kChromatic));     // only 48 kHz
	TASK_CHECK(!s.setAutoTune(kSr, 0u));                 // empty class set
	TASK_CHECK(!s.setAutoTune(kSr, 1u << 12));           // high bit must be clear
	TASK_CHECK(!s.setAutoTune(kSr, 0xFFFFu));            // all high bits set
	TASK_CHECK(!s.setAutoTune(kSr, kChromatic, 399.9));  // concertA too low
	TASK_CHECK(!s.setAutoTune(kSr, kChromatic, 480.1));  // concertA too high
	TASK_CHECK(!s.setAutoTune(kSr, kChromatic, std::numeric_limits<double>::infinity()));
	TASK_CHECK(!s.setAutoTune(kSr, kChromatic, std::nan("")));
	TASK_CHECK(!s.autoTuneActive()); // rejected calls leave configuration untouched

	Stretch badBlock(7);
	badBlock.configure(1, 1024, 256);
	TASK_CHECK(!badBlock.setAutoTune(kSr, kChromatic)); // requires 2048/256

	Stretch three(7);
	three.configure(3, kBlock, kHop);
	TASK_CHECK(!three.setAutoTune(kSr, kChromatic));     // only 1-2 channels

	TASK_CHECK(s.setAutoTune(kSr, kChromatic, 400.0));   // boundary valid
	TASK_CHECK(s.autoTuneActive());
	TASK_CHECK(!s.setAutoTune(kSr, 0u));                 // invalid while active...
	TASK_CHECK(s.autoTuneActive());                      // ...must not change config
	TASK_CHECK(s.setAutoTune(kSr, kChromatic, 480.0));  // other boundary valid

	Stretch stereo(7);
	stereo.configure(2, kBlock, kHop);
	TASK_CHECK(stereo.setAutoTune(kSr, kChromatic));
	return 0;
}

static int tracking_scale_and_hysteresis() {
	const int n = (int)kSr;
	// Only C and D pitch classes; adjacent notes C4 (60) and D4 (62).
	const unsigned pc = (1u << 0) | (1u << 2);
	const double fC4 = midiFreq(60, 440), fD4 = midiFreq(62, 440);
	const double mid = std::sqrt(fC4*fD4);

	// Nearest-note selection on each side of the log midpoint.
	for (int side = 0; side < 2; ++side) {
		double f = mid*std::pow(2.0, (side ? 60.0 : -60.0)/1200.0);
		auto sig = makeTone(f, n, 1, 0.3, 0, 0);
		auto r = runProcess(sig, 257, false, pc);
		TASK_CHECK(steadyTarget(r.decisions) == (side == 0 ? 60 : 62));
	}
	// Exactly equidistant selects the lower note.
	{
		auto sig = makeTone(mid, n, 1, 0.3, 0, 0);
		auto r = runProcess(sig, 257, false, pc);
		TASK_CHECK(steadyTarget(r.decisions) == 60);
	}
	// Hysteresis: hold C4 past the midpoint, only switching after another 20 cents.
	{
		auto sig = makeGlide(fC4, fD4, n);
		Stretch s(42); s.configure(1, kBlock, kHop); s.reset(); TASK_CHECK(s.setAutoTune(kSr, pc));
		std::vector<Decision> dec;
		s.setAutoTuneCallback([&](const Decision &d) { dec.push_back(d); });
		std::vector<float> out(n);
		for (int i = 0; i < n;) {
			int c = std::min(257, n - i);
			const float *pin[] = {sig.ch[0].data() + i};
			float *pout[] = {out.data() + i};
			s.process(pin, c, pout, c);
			i += c;
		}
		double thresholdHi = mid*std::pow(2.0, 20.0/1200.0);
		bool everPast = false, heldInBand = false, switchedOnlyAfter = false;
		for (const auto &d : dec) {
			if (!d.voiced) continue;
			if (d.detectedFreq > mid) everPast = true;
			if (everPast && d.detectedFreq < thresholdHi && d.targetMidi == 60) heldInBand = true;
			if (d.targetMidi == 62 && d.detectedFreq >= thresholdHi) switchedOnlyAfter = true;
		}
		TASK_CHECK(heldInBand);
		TASK_CHECK(switchedOnlyAfter);
		// Small wobbles around a held note never create alternating targets; count
		// switches only in the stable region, and require no flip-flop back.
		int switches = 0, prev = -1;
		for (const auto &d : dec) {
			if (d.inputSample < 16000 || !d.voiced) continue;
			if (d.targetMidi != prev) { if (prev >= 0) ++switches; prev = d.targetMidi; }
		}
		TASK_CHECK(switches <= 1);
		// and after switching to D4 it must never return to C4
		bool sawD = false, flipBack = false;
		for (const auto &d : dec) {
			if (!d.voiced) continue;
			if (d.targetMidi == 62) sawD = true;
			if (sawD && d.targetMidi == 60) flipBack = true;
		}
		TASK_CHECK(!flipBack);
	}
	return 0;
}

static int tracking_octave_ambiguity() {
	const int n = (int)kSr;
	const double freqs[] = {110.0, 146.83, 223.5, 440.0, 659.25, 880.0};
	for (double f : freqs) {
		// Pure sine, weak fundamental, and missing fundamental (2nd/3rd at 0.4/0.3).
		for (int mode = 0; mode < 3; ++mode) {
			double a1 = mode == 0 ? 0.3 : (mode == 1 ? 0.04 : 0.0);
			auto sig = makeTone(f, n, 1, a1, 0.4, 0.3);
			auto r = runProcess(sig, 31, false, kChromatic);
			int checks = 0;
			long long lastVoiced = -1, firstSteady = -1;
			for (const auto &d : r.decisions) {
				if (d.inputSample < 16000 || !d.voiced) continue;
				TASK_CHECK(std::abs(cents(d.detectedFreq, f)) <= 10.0);
				TASK_CHECK(d.targetMidi >= 45 && d.targetMidi <= 81);
				if (firstSteady < 0) firstSteady = d.inputSample;
				lastVoiced = d.inputSample;
				++checks;
			}
			// Reliably voiced for well over half a second of the stable region.
			TASK_CHECK(checks > 30);
			TASK_CHECK(lastVoiced - firstSteady >= kSr/2);
		}
	}
	return 0;
}

static int tracking_silence_and_noise_release() {
	const int n = 8000, gap = 6000, total = n + gap + n;
	Signal phrase; phrase.channels = 1; phrase.ch.resize(1, std::vector<float>(total, 0.f));
	auto a = makeTone(223.5, n, 1, 0.04, 0.4, 0.3);
	auto b = makeTone(330.0, n, 1, 0.04, 0.4, 0.3);
	for (int i = 0; i < n; ++i) phrase.ch[0][i] = a.ch[0][i];
	for (int i = 0; i < n; ++i) phrase.ch[0][gap + n + i] = b.ch[0][i];

	auto r = runProcess(phrase, 257, false, kChromatic);
	bool releasedInGap = false, secondPhraseFresh = false;
	int lastHeld = -1;
	for (const auto &d : r.decisions) {
		if (d.targetMidi >= 0) lastHeld = d.targetMidi;
		if (d.inputSample > n && d.inputSample < n + gap && d.targetMidi == -1 && d.multiplier == 1.0)
			releasedInGap = true;
		if (d.inputSample >= n + gap && d.voiced) {
			TASK_CHECK(d.targetMidi == 64); // E4, its own note rather than the first phrase's
			secondPhraseFresh = true;
		}
	}
	TASK_CHECK(releasedInGap);
	TASK_CHECK(secondPhraseFresh);

	// Fixed-seed uniform white noise is never treated as voiced.
	auto noise = makeNoise((int)kSr, 12345u, 0.5);
	auto rn = runProcess(noise, 31, false, kChromatic);
	for (const auto &d : rn.decisions) TASK_CHECK(!d.voiced && d.targetMidi == -1 && d.multiplier == 1.0);

	// Near-silence (below the 1e-6 amplitude level) is never voiced either.
	Signal quiet; quiet.channels = 1; quiet.ch.resize(1, std::vector<float>((int)kSr, 5e-7f));
	auto rq = runProcess(quiet, 257, false, kChromatic);
	for (const auto &d : rq.decisions) TASK_CHECK(!d.voiced);
	(void)lastHeld;
	return 0;
}

// ---------------------------------------------------------------------------
// alignment group
// ---------------------------------------------------------------------------

static int alignment_chunking_decisions() {
	auto sig = makeTone(223.5, (int)kSr, 1, 0.04, 0.4, 0.3);
	auto whole = runProcess(sig, (int)kSr, false, kChromatic);
	auto c257 = runProcess(sig, 257, false, kChromatic);
	auto c31 = runProcess(sig, 31, false, kChromatic);
	auto c1 = runProcess(sig, 1, false, kChromatic);
	TASK_CHECK(whole.decisions.size() == c257.decisions.size());
	TASK_CHECK(whole.decisions.size() == c31.decisions.size());
	TASK_CHECK(whole.decisions.size() == c1.decisions.size());
	for (size_t k = 0; k < whole.decisions.size(); ++k) {
		TASK_CHECK(sameDecision(whole.decisions[k], c257.decisions[k]));
		TASK_CHECK(sameDecision(whole.decisions[k], c31.decisions[k]));
		TASK_CHECK(sameDecision(whole.decisions[k], c1.decisions[k]));
	}
	// One report per analysis window, centres on the hop grid from the reset point.
	long long expected = -whole.inputLatency;
	for (const auto &d : whole.decisions) {
		TASK_CHECK(d.inputSample == expected);
		expected += kHop;
	}
	return 0;
}

static int alignment_chunking_pcm() {
	auto sig = makeTone(223.5, (int)kSr, 1, 0.04, 0.4, 0.3);
	auto whole = runProcess(sig, (int)kSr, false, kChromatic);
	for (int chunk : {257, 31, 1}) {
		auto r = runProcess(sig, chunk, false, kChromatic);
		float maxDiff = 0;
		for (int i = 0; i < sig.samples(); ++i)
			maxDiff = std::max(maxDiff, std::abs(whole.out[0][i] - r.out[0][i]));
		TASK_CHECK(maxDiff <= 2e-5f);
	}
	return 0;
}

static int alignment_split_computation() {
	auto sig = makeTone(223.5, (int)kSr, 1, 0.04, 0.4, 0.3);
	auto normal = runProcess(sig, 257, false, kChromatic);
	auto split = runProcess(sig, 257, true, kChromatic);
	TASK_CHECK(normal.inputLatency == split.inputLatency);
	TASK_CHECK(split.outputLatency == normal.outputLatency + kHop);
	TASK_CHECK(normal.decisions.size() == split.decisions.size());
	for (size_t k = 0; k < normal.decisions.size(); ++k)
		TASK_CHECK(sameDecision(normal.decisions[k], split.decisions[k]));

	// Compare audio only after removing the extra reported output latency.
	int delay = split.outputLatency - normal.outputLatency;
	float maxDiff = 0;
	for (int i = 0; i + delay < sig.samples(); ++i)
		maxDiff = std::max(maxDiff, std::abs(normal.out[0][i] - split.out[0][i + delay]));
	TASK_CHECK(maxDiff <= 2e-5f);

	// Split mode must stay chunking-invariant as well.
	auto split1 = runProcess(sig, 1, true, kChromatic);
	TASK_CHECK(split.decisions.size() == split1.decisions.size());
	for (size_t k = 0; k < split.decisions.size(); ++k)
		TASK_CHECK(sameDecision(split.decisions[k], split1.decisions[k]));
	return 0;
}

static int alignment_stereo_unified_multiplier() {
	auto sig = makeTone(223.5, (int)kSr, 2, 0.04, 0.4, 0.3);
	auto r = runProcess(sig, 257, false, kChromatic);
	int voiced = 0, target = -1;
	for (const auto &d : r.decisions) {
		if (d.inputSample < 16000 || !d.voiced) continue;
		++voiced;
		target = d.targetMidi;
		// A single decision/multiplier drives both channels.
		TASK_CHECK(d.multiplier > 0.5 && d.multiplier < 2.0);
	}
	TASK_CHECK(voiced > 50 && target >= 45);
	// Both channels are produced and stay finite.
	for (int i = 12000; i < 36000; ++i) {
		TASK_CHECK(std::isfinite(r.out[0][i]) && std::isfinite(r.out[1][i]));
	}
	return 0;
}

// ---------------------------------------------------------------------------
// render group (output pitch always measured from the rendered PCM)
// ---------------------------------------------------------------------------

static int render_pure_and_harmonic_pitch() {
	const double freqs[] = {110.0, 223.5, 440.0, 880.0};
	for (double f : freqs) {
		// Pure sine.
		{
			auto sig = makeTone(f, (int)kSr, 1, 0.3, 0, 0);
			auto r = runProcess(sig, 257, false, kChromatic);
			int note = steadyTarget(r.decisions);
			TASK_CHECK(note >= 45 && note <= 81);
			double got = measurePitch(r.out[0], midiFreq(note, 440));
			TASK_CHECK(std::abs(cents(got, midiFreq(note, 440))) <= 10.0);
		}
		// Weak and missing fundamentals.
		for (double a1 : {0.04, 0.0}) {
			auto sig = makeTone(f, (int)kSr, 1, a1, 0.4, 0.3);
			auto r = runProcess(sig, 31, false, kChromatic);
			int note = steadyTarget(r.decisions);
			TASK_CHECK(note >= 45 && note <= 81);
			double got = measurePitch(r.out[0], midiFreq(note, 440));
			TASK_CHECK(std::abs(cents(got, midiFreq(note, 440))) <= 10.0);
		}
	}
	return 0;
}

static int render_concert_pitch_reference() {
	// With concertA = 430 the snapped target frequency follows that reference.
	auto sig = makeTone(223.5, (int)kSr, 1, 0.04, 0.4, 0.3);
	auto r = runProcess(sig, 257, false, kChromatic, 430.0);
	int note = steadyTarget(r.decisions);
	TASK_CHECK(note >= 45 && note <= 81);
	double target = midiFreq(note, 430.0);
	double got = measurePitch(r.out[0], target);
	TASK_CHECK(std::abs(cents(got, target)) <= 10.0);
	return 0;
}

static int render_stereo_antiphase() {
	auto sig = makeTone(223.5, (int)kSr, 2, 0.04, 0.4, 0.3);
	auto r = runProcess(sig, 257, true, kChromatic);
	double anti = 0, energy = 0;
	for (int i = 12000; i < 36000; ++i) {
		anti = std::max(anti, double(std::abs(r.out[0][i] + r.out[1][i])));
		energy += r.out[0][i]*r.out[0][i];
	}
	TASK_CHECK(energy/24000.0 > 0.01);
	TASK_CHECK(anti < 2e-5); // negative correlation preserved
	int note = steadyTarget(r.decisions);
	double got = measurePitch(r.out[0], midiFreq(note, 440));
	TASK_CHECK(std::abs(cents(got, midiFreq(note, 440))) <= 10.0);
	return 0;
}

static int render_seek_after_note_switch() {
	const int n = (int)kSr;
	auto phraseA = makeTone(223.5, n, 1, 0.04, 0.4, 0.3); // G3
	auto phraseB = makeTone(440.0, n, 1, 0.04, 0.4, 0.3);  // A4
	Stretch s(42); s.configure(1, kBlock, kHop); s.reset(); TASK_CHECK(s.setAutoTune(kSr, kChromatic));
	std::vector<Decision> dec;
	s.setAutoTuneCallback([&](const Decision &d) { dec.push_back(d); });
	std::vector<float> out(n);
	for (int i = 0; i < n;) {
		int c = std::min(257, n - i);
		const float *pin[] = {phraseA.ch[0].data() + i};
		float *pout[] = {out.data() + i};
		s.process(pin, c, pout, c);
		i += c;
	}
	TASK_CHECK(steadyTarget(dec) == 57);

	// Seek into phrase B: history prerolls the vocoder, but auto-tune restarts state.
	int seekLen = s.seekLength();
	const float *seekPtr[] = {phraseB.ch[0].data()};
	s.seek(seekPtr, seekLen, 1.0);
	dec.clear();
	for (int i = 0; i < n;) {
		int c = std::min(257, n - i);
		const float *pin[] = {phraseB.ch[0].data() + i};
		float *pout[] = {out.data() + i};
		s.process(pin, c, pout, c);
		i += c;
	}
	int noteB = steadyTarget(dec);
	TASK_CHECK(noteB == 69); // fresh target from the new segment
	double got = measurePitch(out, midiFreq(noteB, 440));
	TASK_CHECK(std::abs(cents(got, midiFreq(noteB, 440))) <= 10.0);
	return 0;
}

static int render_manual_path_parity() {
	const int n = (int)kSr;
	auto sig = makeTone(223.5, n, 1, 0.04, 0.4, 0.3);

	Stretch plain(42); plain.configure(1, kBlock, kHop); plain.reset(); plain.setTransposeFactor(1.0f);
	Stretch toggled(42); toggled.configure(1, kBlock, kHop); toggled.reset();
	TASK_CHECK(toggled.setAutoTune(kSr, kChromatic));
	toggled.disableAutoTune();
	TASK_CHECK(!toggled.autoTuneActive());

	std::vector<float> o1(n), o2(n);
	for (int i = 0; i < n;) {
		int c = std::min(257, n - i);
		const float *pin[] = {sig.ch[0].data() + i};
		float *q1[] = {o1.data() + i}, *q2[] = {o2.data() + i};
		plain.process(pin, c, q1, c);
		toggled.process(pin, c, q2, c);
		i += c;
	}
	float maxDiff = 0;
	for (int i = 0; i < n; ++i) maxDiff = std::max(maxDiff, std::abs(o1[i] - o2[i]));
	TASK_CHECK(maxDiff == 0.0f); // auto mode off => identical to the original path

	// Manual transpose remains usable and keeps its multiplier behaviour.
	Stretch manual(42); manual.configure(1, kBlock, kHop); manual.reset(); manual.setTransposeFactor(1.1f);
	TASK_CHECK(!manual.autoTuneActive());
	return 0;
}

} // namespace

const struct task_case task_cases[] = {
	{"tracking", "api_validation", tracking_api_validation},
	{"tracking", "scale_and_hysteresis", tracking_scale_and_hysteresis},
	{"tracking", "octave_ambiguity", tracking_octave_ambiguity},
	{"tracking", "silence_and_noise_release", tracking_silence_and_noise_release},

	{"alignment", "chunking_decisions", alignment_chunking_decisions},
	{"alignment", "chunking_pcm", alignment_chunking_pcm},
	{"alignment", "split_computation", alignment_split_computation},
	{"alignment", "stereo_unified_multiplier", alignment_stereo_unified_multiplier},

	{"render", "pure_and_harmonic_pitch", render_pure_and_harmonic_pitch},
	{"render", "concert_pitch_reference", render_concert_pitch_reference},
	{"render", "stereo_antiphase", render_stereo_antiphase},
	{"render", "seek_after_note_switch", render_seek_after_note_switch},
	{"render", "manual_path_parity", render_manual_path_parity},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
