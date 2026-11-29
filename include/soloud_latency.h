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
// The public entry points are Soloud::prepareFilterLatencyCompensation()
// and Soloud::getFilterLatencyCompensationFrames(). Filter instances report
// their pure delay through FilterInstance::getLatencyFrames(). The helpers
// declared below are internal plumbing used by the core mixing path
// (Soloud::mixBus_internal) and by Soloud::deinit().

#ifndef SOLOUD_LATENCY_H
#define SOLOUD_LATENCY_H

#include "soloud.h"

namespace SoLoud
{
	// Discard a prepared compensation plan: frees every per-voice delay line
	// and resets all compensation bookkeeping, including the engine flags.
	void latencyCompClearPlan_internal(Soloud *aSoloud);

	// Run the per-voice compensation delay line at a bus input junction.
	// aBuffer holds one voice's planar data: aChannels planes of aBufferSize
	// floats, with aSamples valid frames per plane. Each channel plane is
	// delayed independently; the planar stride (aBufferSize) must never be
	// treated as a frame count.
	void latencyCompApplyVoice_internal(AudioSourceInstance *aVoice,
		float *aBuffer, unsigned int aSamples, unsigned int aBufferSize,
		unsigned int aChannels);

	// Build the compensation plan. Implements
	// Soloud::prepareFilterLatencyCompensation(); takes the audio mutex itself.
	result latencyCompPrepare_internal(Soloud *aSoloud);
}

#endif
