/*******************************************************************************
 * Copyright 2009-2016 Jörg Müller
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 ******************************************************************************/

/**
 * @file playback_curve.cpp
 * @ingroup examples
 *
 * Demonstrates a local playback speed curve on a SequenceEntry. A stereo
 * source with positive and negative samples is generated in memory, a
 * continuously changing rate curve is installed and the resampled result is
 * written as interleaved 32 bit float PCM.
 *
 * Time mapping (see include/sequence/PlaybackCurve.h for the full story):
 * for output frame n at scene rate R, scene time is n/R. Inside the entry the
 * source second is skip plus the integral of the curve rate over
 * (n/R - begin); the fractional source frame is linearly interpolated and
 * positions beyond the material read as zero. Entries without a curve keep
 * using the ordinary animated pitch path, and clearing the curve restores it.
 */

#include "ISound.h"
#include "IReader.h"
#include "sequence/Sequence.h"
#include "sequence/SequenceEntry.h"
#include "sequence/PlaybackCurve.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>

namespace
{
	const int SOURCE_FRAMES = 16384;
	const int SOURCE_RATE = 48000;
	const int SCENE_RATE = 44100;
	const int OUTPUT_FRAMES = 512;

	/**
	 * Deterministic stereo source: the left channel alternates around a
	 * positive bias, the right channel around a negative one, so both signs
	 * occur and the two channels stay distinguishable.
	 */
	class GeneratedSound : public aud::ISound
	{
	private:
		class GeneratedReader : public aud::IReader
		{
		private:
			int m_position = 0;

		public:
			virtual bool isSeekable() const
			{
				return true;
			}

			virtual void seek(int position)
			{
				m_position = position;
			}

			virtual int getLength() const
			{
				return SOURCE_FRAMES;
			}

			virtual int getPosition() const
			{
				return m_position;
			}

			virtual aud::Specs getSpecs() const
			{
				return aud::Specs{ SOURCE_RATE, aud::CHANNELS_STEREO };
			}

			virtual void read(int& length, bool& eos, aud::sample_t* buffer)
			{
				length = std::max(0, std::min(length, SOURCE_FRAMES - m_position));

				for(int i = 0; i < length; i++)
				{
					const int n = m_position + i;
					const float phase = 2.0f * float(M_PI) * (n % 96) / 96.0f;
					buffer[2 * i] = 0.35f + 0.25f * std::sin(phase);
					buffer[2 * i + 1] = -0.3f + 0.2f * std::cos(phase * 1.5f);
				}

				m_position += length;
				eos = m_position >= SOURCE_FRAMES;
			}
		};

	public:
		virtual std::shared_ptr<aud::IReader> createReader()
		{
			return std::make_shared<GeneratedReader>();
		}
	};
}

int main(int argc, char** argv)
{
	if(argc != 2)
	{
		std::cerr << "usage: " << argv[0] << " output.f32" << std::endl;
		return 1;
	}

	auto sound = std::make_shared<GeneratedSound>();

	aud::Specs scene_specs{ SCENE_RATE, aud::CHANNELS_STEREO };
	aud::Sequence sequence(scene_specs, 24, false);

	// half second entry, starting 100 ms into the source material
	auto entry = sequence.add(sound, 0.0, 0.5, 0.1);

	// speed ramps up and down again instead of staying constant
	std::vector<aud::PlaybackPoint> curve{
		{0.0, 1.0},
		{0.1, 2.0},
		{0.25, 0.5},
		{0.5, 1.5}
	};
	entry->setPlaybackCurve(curve);

	auto reader = sequence.createReader();

	std::vector<aud::sample_t> pcm(OUTPUT_FRAMES * 2);
	bool eos = false;
	int length = OUTPUT_FRAMES;
	reader->read(length, eos, pcm.data());

	if(length != OUTPUT_FRAMES)
	{
		std::cerr << "short read: " << length << std::endl;
		return 2;
	}

	std::ofstream output(argv[1], std::ios::binary | std::ios::trunc);
	if(!output)
	{
		std::cerr << "cannot open " << argv[1] << std::endl;
		return 3;
	}
	output.write(reinterpret_cast<const char*>(pcm.data()),
	             std::streamsize(pcm.size() * sizeof(aud::sample_t)));

	if(!output)
	{
		std::cerr << "write failed" << std::endl;
		return 4;
	}

	std::cout << "PLAYBACK_CURVE_EXAMPLE frames=" << OUTPUT_FRAMES
	          << " scene_rate=" << SCENE_RATE << std::endl;
	return 0;
}
