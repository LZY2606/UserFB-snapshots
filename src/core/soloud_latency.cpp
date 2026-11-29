/*
SoLoud audio engine
Copyright (c) 2013-2020 Jari Komppa

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

   1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.

   2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.

   3. This notice may not be removed or altered from any source
   distribution.
*/

// Optional filter latency compensation mode.
//
// The voice graph is a fixed tree of audio source voices and bus voices.
// Every voice may carry a chain of filters, each reporting a pure delay via
// FilterInstance::getLatencyFrames(); delays of a chain add up. At every bus
// input junction the sibling paths are aligned by delaying each voice by the
// longest sibling path minus its own path. A bus' own filters then process
// the aligned sum, so the per-level compensation never repeats a delay that
// a nested bus already introduced.
//
// All planning and allocation happens in prepareFilterLatencyCompensation();
// the mixing path only runs the preallocated per-voice ring buffers and does
// no heap allocation.

#include "soloud_internal.h"
#include "soloud_latency.h"
#include <new>
#include <stdint.h>
#include <vector>

namespace SoLoud
{
	namespace
	{
		const uint64_t LATENCY_INVALID = UINT64_MAX;

		void clearPlanLocked(Soloud *aSoloud)
		{
			for (unsigned int i = 0; i < aSoloud->mHighestVoice; i++)
			{
				AudioSourceInstance *voice = aSoloud->mVoice[i];
				if (voice == 0)
					continue;
				delete[] voice->mLatencyCompLine;
				voice->mLatencyCompLine = 0;
				voice->mLatencyCompLinePos = 0;
				voice->mLatencyCompDelay = 0;
				voice->mLatencyCompPath = 0;
			}
			aSoloud->mLatencyCompActive = false;
			aSoloud->mLatencyCompRootFrames = 0;
		}

		struct PlanContext
		{
			Soloud *mSoloud;
			unsigned int mVoiceCount;
			// Parent bus voice index, or UINT_MAX for a root child.
			unsigned int *mParent;
			// Sum of the filter chain delay for each voice.
			uint64_t *mChainLatency;
			// Aligned path latency reaching the voice's parent junction.
			uint64_t *mPathLatency;
			unsigned char *mDone;
			unsigned char *mVisiting;
		};

		uint64_t computePathLatency(PlanContext &aCtx, unsigned int aVoice, unsigned int aDepth)
		{
			if (aCtx.mDone[aVoice])
				return aCtx.mPathLatency[aVoice];
			if (aCtx.mVisiting[aVoice] || aDepth > aCtx.mVoiceCount)
				return LATENCY_INVALID; // cycle in the bus routing

			aCtx.mVisiting[aVoice] = 1;
			uint64_t longestChild = 0;
			for (unsigned int i = 0; i < aCtx.mVoiceCount; i++)
			{
				if (aCtx.mParent[i] != aVoice)
					continue;
				uint64_t child = computePathLatency(aCtx, i, aDepth + 1);
				if (child == LATENCY_INVALID)
					return LATENCY_INVALID;
				if (child > longestChild)
					longestChild = child;
			}
			aCtx.mVisiting[aVoice] = 0;
			aCtx.mDone[aVoice] = 1;
			aCtx.mPathLatency[aVoice] = aCtx.mChainLatency[aVoice] + longestChild;
			return aCtx.mPathLatency[aVoice];
		}
	}

	void latencyCompClearPlan_internal(Soloud *aSoloud)
	{
		aSoloud->lockAudioMutex_internal();
		clearPlanLocked(aSoloud);
		aSoloud->unlockAudioMutex_internal();
	}

	void latencyCompApplyVoice_internal(AudioSourceInstance *aVoice,
		float *aBuffer, unsigned int aSamples, unsigned int aBufferSize,
		unsigned int aChannels)
	{
		unsigned int delay = aVoice->mLatencyCompDelay;
		if (delay == 0)
			return;

		float *ring = aVoice->mLatencyCompLine;
		unsigned int pos = aVoice->mLatencyCompLinePos;

		// Every channel plane owns an independent ring of 'delay' frames;
		// aBufferSize is only the planar stride, never a frame count.
		for (unsigned int c = 0; c < aChannels; c++)
		{
			float *plane = aBuffer + c * aBufferSize;
			float *channelRing = ring + c * delay;
			unsigned int p = pos;
			for (unsigned int i = 0; i < aSamples; i++)
			{
				float sample = plane[i];
				plane[i] = channelRing[p];
				channelRing[p] = sample;
				p++;
				if (p == delay)
					p = 0;
			}
		}

		aVoice->mLatencyCompLinePos = (pos + aSamples) % delay;
	}

	result latencyCompPrepare_internal(Soloud *aSoloud)
	{
		// Latency is reported in 48kHz frames; other rates are out of scope.
		if (aSoloud->mSamplerate == 0 || aSoloud->mSamplerate != 48000)
			return INVALID_PARAMETER;
		if (aSoloud->mChannels != 1 && aSoloud->mChannels != 2 && aSoloud->mChannels != 6)
			return INVALID_PARAMETER;

		aSoloud->lockAudioMutex_internal();

		// The plan is fixed for the whole render; no re-prepare once mixing ran.
		if (aSoloud->mLatencyCompLocked)
		{
			aSoloud->unlockAudioMutex_internal();
			return INVALID_PARAMETER;
		}

		// Replace any earlier plan wholesale; a failure below leaves nothing.
		clearPlanLocked(aSoloud);

		for (unsigned int i = 0; i < FILTERS_PER_STREAM; i++)
		{
			if (aSoloud->mFilterInstance[i])
			{
				aSoloud->unlockAudioMutex_internal();
				return INVALID_PARAMETER;
			}
		}

		const unsigned int n = aSoloud->mHighestVoice;
		std::vector<unsigned int> parent(n, UINT_MAX);
		std::vector<uint64_t> chain(n, 0);
		std::vector<uint64_t> path(n, 0);
		std::vector<unsigned char> done(n, 0);
		std::vector<unsigned char> visiting(n, 0);

		for (unsigned int i = 0; i < n; i++)
		{
			AudioSourceInstance *voice = aSoloud->mVoice[i];
			if (voice == 0)
				continue;

			// Supported configuration: fixed routing, continuous voices,
			// no 3D, pause, delayed start or rate/pitch resampling.
			if (voice->mFlags & (AudioSourceInstance::PAUSED |
				AudioSourceInstance::PROCESS_3D |
				AudioSourceInstance::LISTENER_RELATIVE |
				AudioSourceInstance::INAUDIBLE))
			{
				aSoloud->unlockAudioMutex_internal();
				return INVALID_PARAMETER;
			}
			if (voice->mDelaySamples != 0)
			{
				aSoloud->unlockAudioMutex_internal();
				return INVALID_PARAMETER;
			}
			if (voice->mChannels != 1 && voice->mChannels != 2 && voice->mChannels != 6)
			{
				aSoloud->unlockAudioMutex_internal();
				return INVALID_PARAMETER;
			}
			if (voice->mBaseSamplerate != 48000.0f ||
				voice->mSamplerate != 48000.0f ||
				voice->mSetRelativePlaySpeed != 1.0f ||
				voice->mOverallRelativePlaySpeed != 1.0f)
			{
				aSoloud->unlockAudioMutex_internal();
				return INVALID_PARAMETER;
			}

			// The parent must be a live bus voice; handle 0 is the root bus.
			unsigned int busHandle = voice->mBusHandle;
			if (busHandle != 0)
			{
				int parentVoice = aSoloud->getVoiceFromHandle_internal(busHandle);
				if (parentVoice < 0 ||
					parentVoice >= (int)n ||
					aSoloud->mVoice[parentVoice] == 0 ||
					!aSoloud->mVoice[parentVoice]->isBusInstance())
				{
					aSoloud->unlockAudioMutex_internal();
					return INVALID_PARAMETER;
				}
				parent[i] = (unsigned int)parentVoice;
			}

			uint64_t latency = 0;
			for (unsigned int f = 0; f < FILTERS_PER_STREAM; f++)
			{
				if (voice->mFilter[f])
					latency += voice->mFilter[f]->getLatencyFrames();
			}
			chain[i] = latency;
		}

		PlanContext ctx;
		ctx.mSoloud = aSoloud;
		ctx.mVoiceCount = n;
		ctx.mParent = parent.data();
		ctx.mChainLatency = chain.data();
		ctx.mPathLatency = path.data();
		ctx.mDone = done.data();
		ctx.mVisiting = visiting.data();

		uint64_t rootLatency = 0;
		for (unsigned int i = 0; i < n; i++)
		{
			if (parent[i] != UINT_MAX)
				continue;
			uint64_t p = computePathLatency(ctx, i, 0);
			if (p == LATENCY_INVALID)
			{
				aSoloud->unlockAudioMutex_internal();
				return INVALID_PARAMETER;
			}
			if (p > rootLatency)
				rootLatency = p;
		}
		if (rootLatency > UINT_MAX)
		{
			aSoloud->unlockAudioMutex_internal();
			return INVALID_PARAMETER;
		}

		// Delay each voice by the longest path at its own parent junction.
		for (unsigned int i = 0; i < n; i++)
		{
			AudioSourceInstance *voice = aSoloud->mVoice[i];
			if (voice == 0)
				continue;

			uint64_t longestSibling;
			if (parent[i] == UINT_MAX)
			{
				longestSibling = rootLatency;
			}
			else
			{
				unsigned int p = parent[i];
				// Strip the bus' own filter chain from its path latency.
				longestSibling = path[p] - chain[p];
			}

			if (path[i] > longestSibling || longestSibling - path[i] > UINT_MAX)
			{
				clearPlanLocked(aSoloud);
				aSoloud->unlockAudioMutex_internal();
				return INVALID_PARAMETER;
			}
			unsigned int delay = (unsigned int)(longestSibling - path[i]);
			voice->mLatencyCompDelay = delay;
			voice->mLatencyCompPath = (unsigned int)path[i];
			voice->mLatencyCompLinePos = 0;

			if (delay != 0)
			{
				uint64_t floats = (uint64_t)delay * voice->mChannels;
				if (floats > UINT_MAX)
				{
					clearPlanLocked(aSoloud);
					aSoloud->unlockAudioMutex_internal();
					return INVALID_PARAMETER;
				}
				float *line = new (std::nothrow) float[(size_t)floats];
				if (line == 0)
				{
					clearPlanLocked(aSoloud);
					aSoloud->unlockAudioMutex_internal();
					return OUT_OF_MEMORY;
				}
				for (uint64_t k = 0; k < floats; k++)
					line[k] = 0.0f;
				voice->mLatencyCompLine = line;
			}
		}

		aSoloud->mLatencyCompRootFrames = (unsigned int)rootLatency;
		aSoloud->mLatencyCompActive = true;
		aSoloud->unlockAudioMutex_internal();
		return SO_NO_ERROR;
	}

	result Soloud::prepareFilterLatencyCompensation()
	{
		return latencyCompPrepare_internal(this);
	}

	unsigned int Soloud::getFilterLatencyCompensationFrames() const
	{
		return mLatencyCompActive ? mLatencyCompRootFrames : 0;
	}
}
