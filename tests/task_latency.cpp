/*
Task tests for the optional filter latency compensation mode.

Registered through task_cases in three groups (graph, pcm, blocks); the test
driver in task_support/driver.c supplies main(). Every pulse arrival frame and
amplitude is computed from the graph definition below, not from comparing two
render paths against each other.
*/

#include "task_support/check.h"
#include "soloud.h"
#include "soloud_bus.h"
#include "soloud_filter.h"
#include "soloud_latency.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <tuple>
#include <vector>

namespace
{
	const unsigned ENGINE_RATE = 48000;
	const unsigned WARMUP_FRAMES = 512;
	const unsigned PULSE_FRAME = 2048;
	const unsigned RENDER_FRAMES = 4096;

	// Pure delay filter, mirroring the production baseline; reports its delay
	// through the new latency query.
	struct DelayInstance : SoLoud::FilterInstance
	{
		unsigned mDelay, mPos;
		std::vector<float> mRing;
		explicit DelayInstance(unsigned aDelay) : mDelay(aDelay), mPos(0), mRing(aDelay * 8, 0.0f) {}
		void filter(float *aBuffer, unsigned int aSamples, unsigned int aStride,
			unsigned int aChannels, float, SoLoud::time) override
		{
			if (mDelay == 0)
				return;
			for (unsigned i = 0; i < aSamples; i++)
			{
				for (unsigned c = 0; c < aChannels; c++)
				{
					float &slot = mRing[c * mDelay + mPos];
					float x = aBuffer[c * aStride + i];
					aBuffer[c * aStride + i] = slot;
					slot = x;
				}
				mPos = (mPos + 1) % mDelay;
			}
		}
		unsigned int getLatencyFrames() const override { return mDelay; }
	};

	struct DelayFilter : SoLoud::Filter
	{
		unsigned mDelay;
		explicit DelayFilter(unsigned aDelay) : mDelay(aDelay) {}
		SoLoud::FilterInstance *createInstance() override { return new DelayInstance(mDelay); }
	};

	// Finite pulse source: one pulse per channel at mPulseFrame plus an
	// optional per-channel offset, zeros after the valid material, then
	// hasEnded() lets the engine auto-stop it.
	struct PulseInstance : SoLoud::AudioSourceInstance
	{
		const std::vector<float> *mAmps;
		const std::vector<unsigned> *mOffsets;
		unsigned mPos, mLength, mPulseFrame;
		PulseInstance(const std::vector<float> *aAmps, const std::vector<unsigned> *aOffsets,
			unsigned aLength, unsigned aPulseFrame)
			: mAmps(aAmps), mOffsets(aOffsets), mPos(0), mLength(aLength), mPulseFrame(aPulseFrame) {}
		unsigned int getAudio(float *aBuffer, unsigned int aSamples, unsigned int aStride) override
		{
			for (unsigned c = 0; c < mChannels; c++)
			{
				unsigned pulseAt = mPulseFrame + (mOffsets ? (*mOffsets)[c] : 0u);
				for (unsigned i = 0; i < aSamples; i++)
					aBuffer[c * aStride + i] = (mPos + i == pulseAt) ? (*mAmps)[c] : 0.0f;
			}
			mPos += aSamples;
			return aSamples;
		}
		bool hasEnded() override { return mPos >= mLength; }
	};

	struct PulseSource : SoLoud::AudioSource
	{
		std::vector<float> mAmps;
		std::vector<unsigned> mOffsets;
		unsigned mLength, mPulseFrame;
		PulseSource(unsigned aChannels, const std::vector<float> &aAmps,
			unsigned aLength = 8192, unsigned aPulseFrame = PULSE_FRAME,
			const std::vector<unsigned> &aOffsets = {})
			: mAmps(aAmps), mOffsets(aOffsets), mLength(aLength), mPulseFrame(aPulseFrame)
		{
			mChannels = aChannels;
			mBaseSamplerate = ENGINE_RATE;
		}
		SoLoud::AudioSourceInstance *createInstance() override
		{
			return new PulseInstance(&mAmps, mOffsets.empty() ? 0 : &mOffsets, mLength, mPulseFrame);
		}
	};

	int configureEngine(SoLoud::Soloud &aEngine, unsigned aChannels)
	{
		TASK_CHECK(aEngine.init(0, SoLoud::Soloud::NULLDRIVER, ENGINE_RATE, 1024, aChannels) == SoLoud::SO_NO_ERROR);
		aEngine.setMainResampler(SoLoud::Soloud::RESAMPLER_POINT);
		aEngine.setPostClipScaler(1.0f);
		return 0;
	}

	int configureBus(SoLoud::Bus &aBus, unsigned aChannels)
	{
		TASK_CHECK(aBus.setChannels(aChannels) == SoLoud::SO_NO_ERROR);
		aBus.mBaseSamplerate = ENGINE_RATE;
		aBus.setResampler(SoLoud::Soloud::RESAMPLER_POINT);
		return 0;
	}

	SoLoud::AudioSourceInstance *voiceOf(SoLoud::Soloud &aEngine, SoLoud::handle aHandle)
	{
		int v = aEngine.getVoiceFromHandle_internal(aHandle);
		return v < 0 ? 0 : aEngine.mVoice[v];
	}

	// Render aEngine output in fixed-size chunks (chunk == frames means one mix).
	std::vector<float> render(SoLoud::Soloud &aEngine, unsigned aFrames,
		unsigned aChannels, unsigned aChunk)
	{
		std::vector<float> out;
		out.reserve((size_t)aFrames * aChannels);
		unsigned done = 0;
		while (done < aFrames)
		{
			unsigned n = aFrames - done;
			if (n > aChunk)
				n = aChunk;
			std::vector<float> block((size_t)n * aChannels);
			aEngine.mix(block.data(), n);
			out.insert(out.end(), block.begin(), block.end());
			done += n;
		}
		return out;
	}

	void warmup(SoLoud::Soloud &aEngine, unsigned aChannels)
	{
		std::vector<float> silence(WARMUP_FRAMES * aChannels);
		aEngine.mix(silence.data(), WARMUP_FRAMES);
	}

	float sampleAt(const std::vector<float> &aPcm, unsigned aChannels,
		unsigned aFrame, unsigned aChannel)
	{
		return aPcm[(size_t)aFrame * aChannels + aChannel];
	}

	int checkOnlyPulseAt(const std::vector<float> &aPcm, unsigned aChannels,
		unsigned aChannel, unsigned aFrame, float aAmplitude)
	{
		for (unsigned f = 0; f < RENDER_FRAMES; f++)
		{
			float got = sampleAt(aPcm, aChannels, f, aChannel);
			if (f == aFrame)
			{
				if (std::fabs(got - aAmplitude) > 1e-5f)
				{
					std::fprintf(stderr, "pulse ch=%u frame=%u got=%g want=%g\n",
						aChannel, f, got, aAmplitude);
					TASK_CHECK(0);
				}
			}
			else if (std::fabs(got) > 1e-6f)
			{
				std::fprintf(stderr, "unexpected signal ch=%u frame=%u got=%g\n",
					aChannel, f, got);
				TASK_CHECK(0);
			}
		}
		return 0;
	}

	int comparePcm(const std::vector<float> &aA, const std::vector<float> &aB)
	{
		TASK_CHECK(aA.size() == aB.size());
		for (size_t i = 0; i < aA.size(); i++)
		{
			if (std::fabs(aA[i] - aB[i]) > 1e-5f)
			{
				std::fprintf(stderr, "block mismatch index=%zu a=%g b=%g\n", i, aA[i], aB[i]);
				TASK_CHECK(0);
			}
		}
		return 0;
	}

	// ------------------------------------------------------------------
	// graph group: plan construction, validation and lifecycle only
	// ------------------------------------------------------------------

	int graphRootSiblings()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d0(0), d100(100), d250(250);
		PulseSource a(2, {0.10f, 0.11f}), b(2, {0.20f, 0.21f}), c(2, {0.30f, 0.31f});
		a.setFilter(0, &d0);
		b.setFilter(0, &d100);
		c.setFilter(0, &d250);
		SoLoud::handle ha = engine.play(a);
		SoLoud::handle hb = engine.play(b);
		SoLoud::handle hc = engine.play(c);

		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		// Longest root path is the 250-frame branch.
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 250);
		// Per-voice: junction delay = 250 - own path; path = own filter chain.
		TASK_CHECK(voiceOf(engine, ha)->mLatencyCompPath == 0);
		TASK_CHECK(voiceOf(engine, ha)->mLatencyCompDelay == 250);
		TASK_CHECK(voiceOf(engine, hb)->mLatencyCompPath == 100);
		TASK_CHECK(voiceOf(engine, hb)->mLatencyCompDelay == 150);
		TASK_CHECK(voiceOf(engine, hc)->mLatencyCompPath == 250);
		TASK_CHECK(voiceOf(engine, hc)->mLatencyCompDelay == 0);
		TASK_CHECK(voiceOf(engine, ha)->mLatencyCompLine != 0);
		TASK_CHECK(voiceOf(engine, hc)->mLatencyCompLine == 0);
		engine.deinit();
		return 0;
	}

	int graphChainedFilters()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d30(30), d45(45);
		PulseSource chained(2, {0.1f, 0.2f}), bypass(2, {0.3f, 0.4f});
		chained.setFilter(0, &d30);
		chained.setFilter(1, &d45); // chain latency must add: 30 + 45 = 75
		SoLoud::handle hc = engine.play(chained);
		SoLoud::handle hb = engine.play(bypass);

		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 75);
		TASK_CHECK(voiceOf(engine, hc)->mLatencyCompPath == 75);
		TASK_CHECK(voiceOf(engine, hc)->mLatencyCompDelay == 0);
		TASK_CHECK(voiceOf(engine, hb)->mLatencyCompPath == 0);
		TASK_CHECK(voiceOf(engine, hb)->mLatencyCompDelay == 75);
		engine.deinit();
		return 0;
	}

	int graphThreeLevelBus()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter bus1Filter(10), bus2Filter(20), d40(40);
		SoLoud::Bus bus1, bus2;
		configureBus(bus1, 2);
		configureBus(bus2, 2);
		bus1.setFilter(0, &bus1Filter);
		bus2.setFilter(0, &bus2Filter);

		PulseSource srcPlain(2, {0.1f, 0.2f}), srcDelayed(2, {0.3f, 0.4f});
		srcDelayed.setFilter(0, &d40);
		PulseSource rootBypass(2, {0.5f, 0.6f});

		SoLoud::handle hBus1 = engine.play(bus1);
		SoLoud::handle hBus2 = bus1.play(bus2);
		SoLoud::handle hPlain = bus2.play(srcPlain);
		SoLoud::handle hDelayed = bus2.play(srcDelayed);
		SoLoud::handle hBypass = engine.play(rootBypass);

		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		// bus2 junction: paths 0 and 40 -> aligned to 40; bus2 path = 20 + 40 = 60
		TASK_CHECK(voiceOf(engine, hPlain)->mLatencyCompDelay == 40);
		TASK_CHECK(voiceOf(engine, hDelayed)->mLatencyCompDelay == 0);
		TASK_CHECK(voiceOf(engine, hBus2)->mLatencyCompPath == 60);
		// bus1 has only bus2 as child, so no extra delay there; bus1 path = 10 + 60 = 70
		TASK_CHECK(voiceOf(engine, hBus2)->mLatencyCompDelay == 0);
		TASK_CHECK(voiceOf(engine, hBus1)->mLatencyCompPath == 70);
		TASK_CHECK(voiceOf(engine, hBus1)->mLatencyCompDelay == 0);
		// root junction aligns the bypass source to the 70-frame bus path
		TASK_CHECK(voiceOf(engine, hBypass)->mLatencyCompPath == 0);
		TASK_CHECK(voiceOf(engine, hBypass)->mLatencyCompDelay == 70);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 70);
		engine.deinit();
		return 0;
	}

	int graphInvalidConfigurations()
	{
		// Uninitialized engine: no sample rate, no plan.
		SoLoud::Soloud uninit;
		TASK_CHECK(uninit.prepareFilterLatencyCompensation() == SoLoud::INVALID_PARAMETER);
		TASK_CHECK(uninit.getFilterLatencyCompensationFrames() == 0);

		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d5(5), d7(7);
		PulseSource src(2, {0.1f, 0.2f});
		src.setFilter(0, &d5);
		SoLoud::handle h = engine.play(src);

		// Global filters are outside the supported graph.
		engine.setGlobalFilter(0, &d7);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::INVALID_PARAMETER);
		engine.setGlobalFilter(0, 0);

		// Paused voices are unsupported.
		PulseSource paused(2, {0.1f, 0.2f});
		SoLoud::handle hp = engine.play(paused, -1.0f, 0.0f, true);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::INVALID_PARAMETER);
		engine.stop(hp);

		// Delayed start is unsupported.
		engine.setDelaySamples(h, 5);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::INVALID_PARAMETER);
		engine.setDelaySamples(h, 0);

		// Non-unit play speed is unsupported.
		TASK_CHECK(engine.setRelativePlaySpeed(h, 1.5f) == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::INVALID_PARAMETER);
		TASK_CHECK(engine.setRelativePlaySpeed(h, 1.0f) == SoLoud::SO_NO_ERROR);

		// Every failure must leave no partial plan behind.
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 0);
		TASK_CHECK(voiceOf(engine, h)->mLatencyCompDelay == 0);
		TASK_CHECK(voiceOf(engine, h)->mLatencyCompLine == 0);

		// Once corrected, preparing succeeds with a clean plan.
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 5);
		engine.deinit();

		// Unsupported sample rate and channel counts.
		SoLoud::Soloud wrongRate;
		TASK_CHECK(wrongRate.init(0, SoLoud::Soloud::NULLDRIVER, 44100, 1024, 2) == SoLoud::SO_NO_ERROR);
		PulseSource s(2, {0.1f, 0.2f});
		wrongRate.play(s);
		TASK_CHECK(wrongRate.prepareFilterLatencyCompensation() == SoLoud::INVALID_PARAMETER);
		wrongRate.deinit();

		SoLoud::Soloud six;
		configureEngine(six, 6);
		PulseSource s6(6, {0.1f, 0.1f, 0.1f, 0.1f, 0.1f, 0.1f});
		six.play(s6);
		TASK_CHECK(six.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		six.deinit();
		return 0;
	}

	int graphLockedAfterMix()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d11(11);
		PulseSource src(2, {0.1f, 0.2f});
		src.setFilter(0, &d11);
		engine.play(src);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 11);

		std::vector<float> block(256 * 2);
		engine.mix(block.data(), 256);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::INVALID_PARAMETER);
		// The existing plan stays in force for the whole render.
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 11);
		engine.deinit();
		return 0;
	}

	int graphDefaultBehaviorUnchanged()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d13(13);
		PulseSource src(2, {0.1f, 0.2f});
		src.setFilter(0, &d13);
		SoLoud::handle h = engine.play(src);
		// Without prepare, no compensation state exists and the query is zero.
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 0);
		TASK_CHECK(voiceOf(engine, h)->mLatencyCompDelay == 0);
		TASK_CHECK(voiceOf(engine, h)->mLatencyCompLine == 0);
		std::vector<float> block(128 * 2);
		engine.mix(block.data(), 128);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 0);
		engine.deinit();
		return 0;
	}

	int graphReinitCleanSlots()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d17(17);
		PulseSource src(2, {0.1f, 0.2f});
		src.setFilter(0, &d17);
		engine.play(src);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 17);
		std::vector<float> block(1024 * 2);
		engine.mix(block.data(), 1024);
		engine.deinit();

		// Re-init, re-play, re-prepare: reused slots start from a clean state.
		configureEngine(engine, 2);
		DelayFilter d23(23);
		PulseSource src2(2, {0.1f, 0.2f});
		src2.setFilter(0, &d23);
		SoLoud::handle h2 = engine.play(src2);
		TASK_CHECK(voiceOf(engine, h2)->mLatencyCompDelay == 0);
		TASK_CHECK(voiceOf(engine, h2)->mLatencyCompLine == 0);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 23);
		TASK_CHECK(voiceOf(engine, h2)->mLatencyCompDelay == 0);
		engine.deinit();
		return 0;
	}

	// ------------------------------------------------------------------
	// pcm group: pulses through the real null-driver mixing path
	// ------------------------------------------------------------------

	int pcmStereoRootAlignment()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d37(37);
		// Distinct left/right signals on both sources.
		PulseSource delayed(2, {0.10f, 0.20f});
		PulseSource bypass(2, {0.05f, 0.07f});
		delayed.setFilter(0, &d37);
		SoLoud::handle hd = engine.play(delayed);
		SoLoud::handle hb = engine.play(bypass);
		engine.setPanAbsolute(hd, 1.0f, 1.0f);
		engine.setPanAbsolute(hb, 1.0f, 1.0f);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 37);

		warmup(engine, 2);
		std::vector<float> pcm = render(engine, RENDER_FRAMES, 2, RENDER_FRAMES);
		// Delayed branch: pulse 2048 + filter 37; bypass: pulse 2048 + comp 37.
		// Measurement region starts after the 512-frame warm-up.
		unsigned arrival = PULSE_FRAME + 37 - WARMUP_FRAMES;
		TASK_CHECK(checkOnlyPulseAt(pcm, 2, 0, arrival, 0.10f + 0.05f) == 0);
		TASK_CHECK(checkOnlyPulseAt(pcm, 2, 1, arrival, 0.20f + 0.07f) == 0);
		engine.deinit();
		return 0;
	}

	int pcmBusFilterWithChainAndBypass()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter busFilter(25), d33(33), d51(51);
		SoLoud::Bus bus;
		configureBus(bus, 2);
		bus.setFilter(0, &busFilter);
		PulseSource chained(2, {0.12f, 0.08f}), bypass(2, {0.04f, 0.09f});
		chained.setFilter(0, &d33);
		chained.setFilter(1, &d51); // chain = 84
		SoLoud::handle hBus = engine.play(bus);
		SoLoud::handle hc = bus.play(chained);
		SoLoud::handle hb = bus.play(bypass);
		engine.setPanAbsolute(hBus, 1.0f, 1.0f);
		engine.setPanAbsolute(hc, 1.0f, 1.0f);
		engine.setPanAbsolute(hb, 1.0f, 1.0f);

		TASK_CHECK(hBus != 0 && hc != 0 && hb != 0);

		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		// Root output latency: bus-junction alignment 84, then bus filter 25.
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 84 + 25);

		warmup(engine, 2);
		std::vector<float> pcm = render(engine, RENDER_FRAMES, 2, RENDER_FRAMES);
		unsigned arrival = PULSE_FRAME + 84 + 25 - WARMUP_FRAMES;
		TASK_CHECK(checkOnlyPulseAt(pcm, 2, 0, arrival, 0.12f + 0.04f) == 0);
		TASK_CHECK(checkOnlyPulseAt(pcm, 2, 1, arrival, 0.08f + 0.09f) == 0);
		engine.deinit();
		return 0;
	}

	int pcmSixChannel()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 6);
		DelayFilter d64(64);
		std::vector<float> ampsA, ampsB;
		std::vector<unsigned> offsets;
		for (unsigned c = 0; c < 6; c++)
		{
			ampsA.push_back(0.02f * (c + 1));       // delayed branch
			ampsB.push_back(0.01f * (6 - c));       // bypass branch
			offsets.push_back(c * 3);               // distinct L/R-ish signals
		}
		PulseSource delayed(6, ampsA, 8192, PULSE_FRAME, offsets);
		PulseSource bypass(6, ampsB, 8192, PULSE_FRAME, offsets);
		delayed.setFilter(0, &d64);
		SoLoud::handle hd = engine.play(delayed);
		SoLoud::handle hb = engine.play(bypass);
		for (unsigned c = 0; c < 6; c++)
		{
			engine.setChannelVolume(hd, c, 1.0f);
			engine.setChannelVolume(hb, c, 1.0f);
		}
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 64);

		warmup(engine, 6);
		std::vector<float> pcm = render(engine, RENDER_FRAMES, 6, RENDER_FRAMES);
		for (unsigned c = 0; c < 6; c++)
		{
			// Each channel's pulse carries its own 3-frame offset and merges
			// the two aligned branches.
			unsigned arrival = PULSE_FRAME + c * 3 + 64 - WARMUP_FRAMES;
			TASK_CHECK(checkOnlyPulseAt(pcm, 6, c, arrival, ampsA[c] + ampsB[c]) == 0);
		}
		engine.deinit();
		return 0;
	}

	int pcmMono()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 1);
		DelayFilter d100(100);
		PulseSource delayed(1, {0.30f});
		PulseSource bypass(1, {0.15f});
		delayed.setFilter(0, &d100);
		SoLoud::handle hd = engine.play(delayed);
		SoLoud::handle hb = engine.play(bypass);
		// Pin the mono summation gain to 1.0; the default pan applies cos(pi/4).
		engine.setPanAbsolute(hd, 1.0f, 1.0f);
		engine.setPanAbsolute(hb, 1.0f, 1.0f);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 100);

		warmup(engine, 1);
		std::vector<float> pcm = render(engine, RENDER_FRAMES, 1, RENDER_FRAMES);
		unsigned arrival = PULSE_FRAME + 100 - WARMUP_FRAMES;
		TASK_CHECK(checkOnlyPulseAt(pcm, 1, 0, arrival, 0.45f) == 0);
		engine.deinit();
		return 0;
	}

	int pcmpLongDelayAcrossBlocks()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d777(777); // well over the 512-frame processing granularity
		PulseSource delayed(2, {0.11f, 0.13f});
		PulseSource bypass(2, {0.07f, 0.05f});
		delayed.setFilter(0, &d777);
		SoLoud::handle hd = engine.play(delayed);
		SoLoud::handle hb = engine.play(bypass);
		engine.setPanAbsolute(hd, 1.0f, 1.0f);
		engine.setPanAbsolute(hb, 1.0f, 1.0f);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(engine.getFilterLatencyCompensationFrames() == 777);

		warmup(engine, 2);
		std::vector<float> pcm = render(engine, RENDER_FRAMES, 2, RENDER_FRAMES);
		unsigned arrival = PULSE_FRAME + 777 - WARMUP_FRAMES;
		TASK_CHECK(arrival < RENDER_FRAMES);
		TASK_CHECK(checkOnlyPulseAt(pcm, 2, 0, arrival, 0.11f + 0.07f) == 0);
		TASK_CHECK(checkOnlyPulseAt(pcm, 2, 1, arrival, 0.13f + 0.05f) == 0);
		engine.deinit();
		return 0;
	}

	int pcmAutoStopSource()
	{
		SoLoud::Soloud engine;
		configureEngine(engine, 2);
		DelayFilter d19(19);
		// Material ends at stream frame 1024, inside the measurement region.
		PulseSource finite(2, {0.1f, 0.2f}, 1024, 800);
		finite.setFilter(0, &d19);
		SoLoud::handle h = engine.play(finite);
		engine.setPanAbsolute(h, 1.0f, 1.0f);
		TASK_CHECK(engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);

		warmup(engine, 2);
		std::vector<float> pcm = render(engine, RENDER_FRAMES, 2, RENDER_FRAMES);
		// The auto-stopped voice leaves only silence behind it.
		for (unsigned f = 1024 - WARMUP_FRAMES + 19 + 1; f < RENDER_FRAMES; f++)
		{
			TASK_CHECK(std::fabs(sampleAt(pcm, 2, f, 0)) <= 1e-6f);
			TASK_CHECK(std::fabs(sampleAt(pcm, 2, f, 1)) <= 1e-6f);
		}
		TASK_CHECK(engine.getActiveVoiceCount() == 0);
		engine.deinit();
		return 0;
	}

	// ------------------------------------------------------------------
	// blocks group: chunked output must match a single mix
	// ------------------------------------------------------------------

	// Shared three-level graph: bus1 filter 300, bus2 filter 200, source
	// filter 77, plus a root-level bypass. Total root latency 577 (> 512).
	struct ThreeLevelGraph
	{
		SoLoud::Soloud engine;
		DelayFilter f300, f200, f77;
		SoLoud::Bus bus1, bus2;
		PulseSource srcA, srcB, srcC;
		ThreeLevelGraph()
			: f300(300), f200(200), f77(77),
			  srcA(2, {0.12f, 0.08f}),
			  srcB(2, {0.05f, 0.09f}),
			  srcC(2, {0.03f, 0.04f})
		{
			configureEngine(engine, 2);
			configureBus(bus1, 2);
			configureBus(bus2, 2);
			bus1.setFilter(0, &f300);
			bus2.setFilter(0, &f200);
			srcB.setFilter(0, &f77);
			SoLoud::handle hBus1 = engine.play(bus1);
			SoLoud::handle hBus2 = bus1.play(bus2);
			SoLoud::handle ha = bus2.play(srcA);
			SoLoud::handle hb = bus2.play(srcB);
			SoLoud::handle hc = engine.play(srcC);
			for (SoLoud::handle hnd : {hBus1, hBus2, ha, hb, hc})
				engine.setPanAbsolute(hnd, 1.0f, 1.0f);
		}
	};

	int runThreeLevelChecks(ThreeLevelGraph &g)
	{
		// bus2 junction aligns to 77; bus2 path 200+77=277; bus1 path 300+277=577;
		// root bypass C is delayed by 577; every pulse reaches root at 2048+577.
		TASK_CHECK(g.engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		TASK_CHECK(g.engine.getFilterLatencyCompensationFrames() == 577);
		warmup(g.engine, 2);
		unsigned arrival = PULSE_FRAME + 577 - WARMUP_FRAMES;
		std::vector<float> pcm = render(g.engine, RENDER_FRAMES, 2, RENDER_FRAMES);
		TASK_CHECK(checkOnlyPulseAt(pcm, 2, 0, arrival, 0.12f + 0.05f + 0.03f) == 0);
		TASK_CHECK(checkOnlyPulseAt(pcm, 2, 1, arrival, 0.08f + 0.09f + 0.04f) == 0);
		return 0;
	}

	int blocksThreeLevelWhole()
	{
		ThreeLevelGraph g;
		runThreeLevelChecks(g);
		g.engine.deinit();
		return 0;
	}

	int blocksThreeLevelChunked()
	{
		for (unsigned chunk : {1u, 7u, 257u})
		{
			ThreeLevelGraph g;
			TASK_CHECK(g.engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
			warmup(g.engine, 2);
			std::vector<float> chunked = render(g.engine, RENDER_FRAMES, 2, chunk);

			unsigned arrival = PULSE_FRAME + 577 - WARMUP_FRAMES;
			TASK_CHECK(checkOnlyPulseAt(chunked, 2, 0, arrival, 0.12f + 0.05f + 0.03f) == 0);
			TASK_CHECK(checkOnlyPulseAt(chunked, 2, 1, arrival, 0.08f + 0.09f + 0.04f) == 0);
			g.engine.deinit();
		}
		return 0;
	}

	int blocksThreeLevelCompare()
	{
		ThreeLevelGraph whole;
		TASK_CHECK(whole.engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
		warmup(whole.engine, 2);
		std::vector<float> reference = render(whole.engine, RENDER_FRAMES, 2, RENDER_FRAMES);
		whole.engine.deinit();

		for (unsigned chunk : {1u, 7u, 257u})
		{
			ThreeLevelGraph g;
			TASK_CHECK(g.engine.prepareFilterLatencyCompensation() == SoLoud::SO_NO_ERROR);
			warmup(g.engine, 2);
			std::vector<float> chunked = render(g.engine, RENDER_FRAMES, 2, chunk);
			TASK_CHECK(comparePcm(reference, chunked) == 0);
			g.engine.deinit();
		}
		return 0;
	}

	int blocksStereoCompare()
	{
		auto build = []() {
			SoLoud::Soloud *engine = new SoLoud::Soloud();
			configureEngine(*engine, 2);
			DelayFilter *d = new DelayFilter(129);
			PulseSource *a = new PulseSource(2, {0.10f, 0.20f});
			PulseSource *b = new PulseSource(2, {0.06f, 0.04f});
			a->setFilter(0, d);
			SoLoud::handle ha = engine->play(*a);
			SoLoud::handle hb = engine->play(*b);
			engine->setPanAbsolute(ha, 1.0f, 1.0f);
			engine->setPanAbsolute(hb, 1.0f, 1.0f);
			engine->prepareFilterLatencyCompensation();
			return std::tuple<SoLoud::Soloud *, DelayFilter *, PulseSource *, PulseSource *>(engine, d, a, b);
		};
		auto cleanup = [](std::tuple<SoLoud::Soloud *, DelayFilter *, PulseSource *, PulseSource *> t) {
			// Sources must die while the engine (and its mutex) is still alive,
			// because ~AudioSource() asks the engine to stop its instances.
			delete std::get<2>(t);
			delete std::get<3>(t);
			delete std::get<1>(t);
			std::get<0>(t)->deinit();
			delete std::get<0>(t);
		};

		auto refT = build();
		warmup(*std::get<0>(refT), 2);
		std::vector<float> reference = render(*std::get<0>(refT), RENDER_FRAMES, 2, RENDER_FRAMES);
		unsigned arrival = PULSE_FRAME + 129 - WARMUP_FRAMES;
		TASK_CHECK(checkOnlyPulseAt(reference, 2, 0, arrival, 0.16f) == 0);
		TASK_CHECK(checkOnlyPulseAt(reference, 2, 1, arrival, 0.24f) == 0);
		cleanup(refT);

		for (unsigned chunk : {1u, 7u, 257u})
		{
			auto t = build();
			warmup(*std::get<0>(t), 2);
			std::vector<float> chunked = render(*std::get<0>(t), RENDER_FRAMES, 2, chunk);
			TASK_CHECK(comparePcm(reference, chunked) == 0);
			cleanup(t);
		}
		return 0;
	}

	int blocksSixChannelCompare()
	{
		struct SixGraph
		{
			SoLoud::Soloud engine;
			DelayFilter d257;
			PulseSource a, b;
			SixGraph() : d257(257),
				a(6, {0.05f, 0.04f, 0.03f, 0.02f, 0.01f, 0.009f}),
				b(6, {0.009f, 0.01f, 0.02f, 0.03f, 0.04f, 0.05f})
			{
				configureEngine(engine, 6);
				a.setFilter(0, &d257);
				SoLoud::handle ha = engine.play(a);
				SoLoud::handle hb = engine.play(b);
				for (unsigned c = 0; c < 6; c++)
				{
					engine.setChannelVolume(ha, c, 1.0f);
					engine.setChannelVolume(hb, c, 1.0f);
				}
				engine.prepareFilterLatencyCompensation();
			}
		};

		SixGraph ref;
		warmup(ref.engine, 6);
		std::vector<float> reference = render(ref.engine, RENDER_FRAMES, 6, RENDER_FRAMES);
		unsigned arrival = PULSE_FRAME + 257 - WARMUP_FRAMES;
		// Independently computed per-channel merged amplitudes.
		static const float expect[6] = {
			0.05f + 0.009f, 0.04f + 0.01f, 0.03f + 0.02f,
			0.02f + 0.03f, 0.01f + 0.04f, 0.009f + 0.05f};
		for (unsigned c = 0; c < 6; c++)
			TASK_CHECK(checkOnlyPulseAt(reference, 6, c, arrival, expect[c]) == 0);
		ref.engine.deinit();

		for (unsigned chunk : {1u, 7u, 257u})
		{
			SixGraph g;
			warmup(g.engine, 6);
			std::vector<float> chunked = render(g.engine, RENDER_FRAMES, 6, chunk);
			TASK_CHECK(comparePcm(reference, chunked) == 0);
			g.engine.deinit();
		}
		return 0;
	}

	int blocksMixedChunkSizes()
	{
		auto build = []() {
			SoLoud::Soloud *engine = new SoLoud::Soloud();
			configureEngine(*engine, 1);
			DelayFilter *d = new DelayFilter(53);
			PulseSource *a = new PulseSource(1, {0.2f});
			PulseSource *b = new PulseSource(1, {0.1f});
			a->setFilter(0, d);
			SoLoud::handle ha = engine->play(*a);
			SoLoud::handle hb = engine->play(*b);
			engine->setPanAbsolute(ha, 1.0f, 1.0f);
			engine->setPanAbsolute(hb, 1.0f, 1.0f);
			engine->prepareFilterLatencyCompensation();
			return std::tuple<SoLoud::Soloud *, DelayFilter *, PulseSource *, PulseSource *>(engine, d, a, b);
		};
		auto cleanup = [](std::tuple<SoLoud::Soloud *, DelayFilter *, PulseSource *, PulseSource *> t) {
			// Sources must die while the engine (and its mutex) is still alive,
			// because ~AudioSource() asks the engine to stop its instances.
			delete std::get<2>(t);
			delete std::get<3>(t);
			delete std::get<1>(t);
			std::get<0>(t)->deinit();
			delete std::get<0>(t);
		};

		auto refT = build();
		warmup(*std::get<0>(refT), 1);
		std::vector<float> reference = render(*std::get<0>(refT), RENDER_FRAMES, 1, RENDER_FRAMES);
		TASK_CHECK(checkOnlyPulseAt(reference, 1, 0, PULSE_FRAME + 53 - WARMUP_FRAMES, 0.3f) == 0);
		cleanup(refT);

		auto t = build();
		warmup(*std::get<0>(t), 1);
		SoLoud::Soloud &engine = *std::get<0>(t);
		std::vector<float> mixed;
		mixed.reserve(RENDER_FRAMES);
		static const unsigned pattern[] = {257, 1, 7, 257, 7, 1};
		unsigned done = 0, pi = 0;
		while (done < RENDER_FRAMES)
		{
			unsigned n = RENDER_FRAMES - done;
			if (n > pattern[pi %= 6])
				n = pattern[pi];
			std::vector<float> block(n);
			engine.mix(block.data(), n);
			mixed.insert(mixed.end(), block.begin(), block.end());
			done += n;
			pi++;
		}
		TASK_CHECK(comparePcm(reference, mixed) == 0);
		cleanup(t);
		return 0;
	}
}

const task_case task_cases[] = {	{"graph", "root_siblings", graphRootSiblings},
	{"graph", "chained_filters", graphChainedFilters},
	{"graph", "three_level_bus", graphThreeLevelBus},
	{"graph", "invalid_configurations", graphInvalidConfigurations},
	{"graph", "locked_after_mix", graphLockedAfterMix},
	{"graph", "default_behavior", graphDefaultBehaviorUnchanged},
	{"graph", "reinit_clean_slots", graphReinitCleanSlots},
	{"pcm", "stereo_root_alignment", pcmStereoRootAlignment},
	{"pcm", "bus_chain_bypass", pcmBusFilterWithChainAndBypass},
	{"pcm", "six_channel", pcmSixChannel},
	{"pcm", "mono", pcmMono},
	{"pcm", "long_delay", pcmpLongDelayAcrossBlocks},
	{"pcm", "auto_stop", pcmAutoStopSource},
	{"blocks", "three_level_whole", blocksThreeLevelWhole},
	{"blocks", "three_level_chunked", blocksThreeLevelChunked},
	{"blocks", "three_level_compare", blocksThreeLevelCompare},
	{"blocks", "stereo_compare", blocksStereoCompare},
	{"blocks", "six_channel_compare", blocksSixChannelCompare},
	{"blocks", "mixed_chunk_sizes", blocksMixedChunkSizes},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
