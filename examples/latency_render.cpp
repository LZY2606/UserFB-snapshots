/*
Latency compensation example / smoke test.

Renders a small offline graph through the real SoLoud NULLDRIVER mixing path
into a PCM file, then reads the file back and verifies that the two branches
(delayed filter branch and unfiltered bypass branch) arrive aligned at the
expected frame with the expected merged amplitude.

Usage: latency_render <output.pcm>
Exits with a non-zero status on any failure. No audio device is opened and no
external material is loaded.
*/

#include "soloud.h"
#include "soloud_bus.h"
#include "soloud_filter.h"
#include "soloud_latency.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace
{
	const unsigned ENGINE_RATE = 48000;
	const unsigned WARMUP_FRAMES = 512;
	const unsigned PULSE_FRAME = 2048;
	const unsigned RENDER_FRAMES = 4096;
	const unsigned FILTER_DELAY = 600; // larger than the 512-frame granularity

	struct PcmHeader
	{
		char mMagic[4];
		uint32_t mVersion;
		uint32_t mChannels;
		uint32_t mFrames;
		uint32_t mSamplerate;
		uint32_t mLatency;
	};

	struct DelayInstance : SoLoud::FilterInstance
	{
		unsigned mDelay, mPos;
		std::vector<float> mRing;
		explicit DelayInstance(unsigned aDelay) : mDelay(aDelay), mPos(0), mRing(aDelay * 2, 0.0f) {}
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

	struct PulseInstance : SoLoud::AudioSourceInstance
	{
		const float *mAmps;
		unsigned mPos, mLength;
		PulseInstance(const float *aAmps, unsigned aLength) : mAmps(aAmps), mPos(0), mLength(aLength) {}
		unsigned int getAudio(float *aBuffer, unsigned int aSamples, unsigned int aStride) override
		{
			for (unsigned c = 0; c < mChannels; c++)
				for (unsigned i = 0; i < aSamples; i++)
					aBuffer[c * aStride + i] = (mPos + i == PULSE_FRAME) ? mAmps[c] : 0.0f;
			mPos += aSamples;
			return aSamples;
		}
		bool hasEnded() override { return mPos >= mLength; }
	};

	struct PulseSource : SoLoud::AudioSource
	{
		float mAmps[2];
		unsigned mLength;
		PulseSource(float aLeft, float aRight, unsigned aLength = 8192) : mLength(aLength)
		{
			mChannels = 2;
			mBaseSamplerate = ENGINE_RATE;
			mAmps[0] = aLeft;
			mAmps[1] = aRight;
		}
		SoLoud::AudioSourceInstance *createInstance() override
		{
			return new PulseInstance(mAmps, mLength);
		}
	};

	int fail(const char *aMessage)
	{
		std::fprintf(stderr, "latency_render: %s\n", aMessage);
		return 1;
	}
}

int main(int argc, char **argv)
{
	if (argc != 2)
	{
		std::fprintf(stderr, "usage: %s <output.pcm>\n", argc > 0 ? argv[0] : "latency_render");
		return 1;
	}
	const char *outputPath = argv[1];

	SoLoud::Soloud engine;
	if (engine.init(0, SoLoud::Soloud::NULLDRIVER, ENGINE_RATE, 1024, 2) != SoLoud::SO_NO_ERROR)
		return fail("engine init failed");
	engine.setMainResampler(SoLoud::Soloud::RESAMPLER_POINT);
	engine.setPostClipScaler(1.0f);

	DelayFilter delayFilter(FILTER_DELAY);
	// Distinct left/right material on both branches.
	PulseSource delayed(0.10f, 0.20f);
	PulseSource bypass(0.05f, 0.07f);
	delayed.setFilter(0, &delayFilter);
	SoLoud::handle hDelayed = engine.play(delayed);
	SoLoud::handle hBypass = engine.play(bypass);
	engine.setPanAbsolute(hDelayed, 1.0f, 1.0f);
	engine.setPanAbsolute(hBypass, 1.0f, 1.0f);

	if (engine.prepareFilterLatencyCompensation() != SoLoud::SO_NO_ERROR)
		return fail("prepareFilterLatencyCompensation failed");
	const unsigned latency = engine.getFilterLatencyCompensationFrames();
	if (latency != FILTER_DELAY)
		return fail("unexpected compensation latency");

	// Warm the constant pan/volume gains up with silence before measuring.
	std::vector<float> warm(WARMUP_FRAMES * 2, 0.0f);
	engine.mix(warm.data(), WARMUP_FRAMES);

	std::vector<float> pcm;
	pcm.reserve((size_t)RENDER_FRAMES * 2);
	unsigned rendered = 0;
	while (rendered < RENDER_FRAMES)
	{
		unsigned n = RENDER_FRAMES - rendered;
		if (n > 257) // deliberately chunked output
			n = 257;
		std::vector<float> block((size_t)n * 2);
		engine.mix(block.data(), n);
		pcm.insert(pcm.end(), block.begin(), block.end());
		rendered += n;
	}
	engine.deinit();

	PcmHeader header;
	std::memset(&header, 0, sizeof(header));
	std::memcpy(header.mMagic, "SLPC", 4);
	header.mVersion = 1;
	header.mChannels = 2;
	header.mFrames = RENDER_FRAMES;
	header.mSamplerate = ENGINE_RATE;
	header.mLatency = latency;

	std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
	if (!out)
		return fail("cannot open output file");
	out.write(reinterpret_cast<const char *>(&header), sizeof(header));
	out.write(reinterpret_cast<const char *>(pcm.data()),
		(std::streamsize)pcm.size() * (std::streamsize)sizeof(float));
	if (!out)
		return fail("write failed");
	out.close();

	// Read the file straight back and verify the aligned pulse positions.
	std::ifstream in(outputPath, std::ios::binary);
	if (!in)
		return fail("cannot reopen output file");
	PcmHeader readHeader;
	in.read(reinterpret_cast<char *>(&readHeader), sizeof(readHeader));
	if (!in || std::memcmp(readHeader.mMagic, "SLPC", 4) != 0 ||
		readHeader.mChannels != 2 || readHeader.mFrames != RENDER_FRAMES ||
		readHeader.mSamplerate != ENGINE_RATE || readHeader.mLatency != FILTER_DELAY)
		return fail("header mismatch");

	std::vector<float> readPcm((size_t)RENDER_FRAMES * 2);
	in.read(reinterpret_cast<char *>(readPcm.data()),
		(std::streamsize)readPcm.size() * (std::streamsize)sizeof(float));
	if (!in || in.gcount() != (std::streamsize)readPcm.size() * (std::streamsize)sizeof(float))
		return fail("payload read failed");

	const float expected[2] = {0.10f + 0.05f, 0.20f + 0.07f};
	const unsigned expectedArrival = PULSE_FRAME + FILTER_DELAY - WARMUP_FRAMES;
	for (unsigned c = 0; c < 2; c++)
	{
		unsigned pulseCount = 0;
		unsigned pulseFrame = 0;
		float pulseAmplitude = 0.0f;
		for (unsigned f = 0; f < RENDER_FRAMES; f++)
		{
			float v = readPcm[(size_t)f * 2 + c];
			if (std::fabs(v) > 1e-6f)
			{
				pulseCount++;
				pulseFrame = f;
				pulseAmplitude = v;
			}
		}
		if (pulseCount != 1)
		{
			std::fprintf(stderr, "latency_render: channel %u has %u pulses, expected 1\n", c, pulseCount);
			return 1;
		}
		if (pulseFrame != expectedArrival)
		{
			std::fprintf(stderr, "latency_render: ch%u pulse frame %u, expected %u\n",
				c, pulseFrame, expectedArrival);
			return 1;
		}
		if (std::fabs(pulseAmplitude - expected[c]) > 1e-5f)
		{
			std::fprintf(stderr, "latency_render: ch%u amplitude %g, expected %g\n",
				c, pulseAmplitude, expected[c]);
			return 1;
		}
	}

	std::printf("latency_render: OK latency=%u frames, aligned pulse at frame %u, file=%s\n",
		latency, expectedArrival, outputPath);
	return 0;
}
