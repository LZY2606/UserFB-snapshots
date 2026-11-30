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
 * @file playback_curve_target.cpp
 * @ingroup tests
 *
 * Regression cases for the local SequenceEntry playback speed curve. The file
 * has no main(): task_support/driver.c drives the registered cases.
 */

#include "task_support/check.h"
#include "task_support/fixture.h"
#include "sequence/Sequence.h"
#include "sequence/SequenceEntry.h"
#include "sequence/PlaybackCurve.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

namespace
{
	using aud::PlaybackPoint;

	const int SCENE_RATE = 48000;
	const float TOLERANCE = 2e-5f;

	struct Counters
	{
		int reads = 0;
		int seeks = 0;
		int max_request = 0;
	};

	/**
	 * Configurable finite, seekable test source. Negative tagged sources use
	 * the negated fixture waveform so sound replacements are observable.
	 */
	class TestSound : public aud::ISound
	{
	private:
		class TestReader : public aud::IReader
		{
		private:
			aud::Specs m_specs;
			int m_length;
			int m_tag;
			int m_position = 0;
			std::shared_ptr<Counters> m_counters;

		public:
			TestReader(aud::Specs specs, int length, int tag,
			           std::shared_ptr<Counters> counters) :
				m_specs(specs), m_length(length), m_tag(tag),
				m_counters(counters)
			{
			}

			virtual bool isSeekable() const
			{
				return true;
			}

			virtual void seek(int position)
			{
				m_position = position;
				m_counters->seeks++;
			}

			virtual int getLength() const
			{
				return m_length;
			}

			virtual int getPosition() const
			{
				return m_position;
			}

			virtual aud::Specs getSpecs() const
			{
				return m_specs;
			}

			virtual void read(int& length, bool& eos, aud::sample_t* buffer)
			{
				m_counters->reads++;
				m_counters->max_request = std::max(m_counters->max_request, length);

				length = std::max(0, std::min(length, m_length - m_position));

				for(int i = 0; i < length; i++)
				{
					for(int c = 0; c < int(m_specs.channels); c++)
					{
						float value = fixture::value(m_position + i, c);
						buffer[i * m_specs.channels + c] =
							m_tag < 0 ? -value : value;
					}
				}

				m_position += length;
				eos = m_position >= m_length;
			}
		};

		aud::Specs m_specs;
		int m_length;
		int m_tag;

	public:
		std::shared_ptr<Counters> counters = std::make_shared<Counters>();

		TestSound(aud::Specs specs, int length, int tag = 1) :
			m_specs(specs), m_length(length), m_tag(tag)
		{
		}

		virtual std::shared_ptr<aud::IReader> createReader()
		{
			return std::make_shared<TestReader>(m_specs, m_length, m_tag, counters);
		}
	};

	struct EntryConfig
	{
		double begin;
		double end;
		double skip;
		std::vector<PlaybackPoint> curve;
		int source_rate;
		int source_channels;
		int source_length;
	};

	double curveIntegral(const std::vector<PlaybackPoint>& curve, double u)
	{
		if(u <= 0.0)
			return 0.0;

		double accumulated = 0.0;
		double previous_time = curve[0].time;
		double previous_rate = curve[0].rate;

		for(size_t i = 1; i < curve.size(); i++)
		{
			if(u <= curve[i].time)
			{
				const double duration = u - previous_time;
				const double rate = previous_rate +
					(curve[i].rate - previous_rate) *
					(duration / (curve[i].time - previous_time));
				return accumulated + 0.5 * (previous_rate + rate) * duration;
			}

			accumulated += 0.5 * (previous_rate + curve[i].rate) *
			               (curve[i].time - previous_time);
			previous_time = curve[i].time;
			previous_rate = curve[i].rate;
		}

		return accumulated + previous_rate * (u - previous_time);
	}

	float sourceValue(int frame, int channel, int length, int tag)
	{
		if(frame < 0 || frame >= length)
			return 0.0f;

		const float value = fixture::value(frame, channel);
		return tag < 0 ? -value : value;
	}

	/**
	 * Independent reference implementation of the documented mapping.
	 */
	float expectedSample(const EntryConfig& config, int output_frame,
	                     int output_channel, int scene_channels, int tag = 1)
	{
		const double scene_time = double(output_frame) / double(SCENE_RATE);

		if(scene_time < config.begin || scene_time >= config.end)
			return 0.0f;

		const double local_time = scene_time - config.begin;
		const double source_second =
			config.skip + curveIntegral(config.curve, local_time);
		const double source_frame = source_second * config.source_rate;

		const int frame0 = int(std::floor(source_frame));
		const float fraction = float(source_frame - double(frame0));
		const int frame1 = frame0 + 1;

		if(config.source_channels == 1)
		{
			// mono source is duplicated into every scene channel
			const float low = sourceValue(frame0, 0, config.source_length, tag);
			const float high = sourceValue(frame1, 0, config.source_length, tag);
			return low + fraction * (high - low);
		}

		if(scene_channels == 1)
		{
			// stereo source folded into a mono scene channel
			const float low0 = sourceValue(frame0, 0, config.source_length, tag);
			const float low1 = sourceValue(frame0, 1, config.source_length, tag);
			const float high0 = sourceValue(frame1, 0, config.source_length, tag);
			const float high1 = sourceValue(frame1, 1, config.source_length, tag);
			const float low = 0.5f * (low0 + low1);
			const float high = 0.5f * (high0 + high1);
			return low + fraction * (high - low);
		}

		const float low =
			sourceValue(frame0, output_channel, config.source_length, tag);
		const float high =
			sourceValue(frame1, output_channel, config.source_length, tag);
		return low + fraction * (high - low);
	}

	std::vector<float> readFrames(const std::shared_ptr<aud::IReader>& reader,
	                              int length)
	{
		std::vector<float> buffer(length * reader->getSpecs().channels);
		bool eos = false;
		int got = length;
		reader->read(got, eos, buffer.data());
		if(got != length)
			throw std::runtime_error("unexpected short read");
		return buffer;
	}

	void readChunks(const std::shared_ptr<aud::IReader>& reader,
	                std::vector<float>& output, const std::vector<int>& chunks)
	{
		bool eos = false;
		for(int chunk : chunks)
		{
			std::vector<float> buffer(chunk * reader->getSpecs().channels);
			int got = chunk;
			reader->read(got, eos, buffer.data());
			if(got != chunk)
				throw std::runtime_error("unexpected short chunk read");
			output.insert(output.end(), buffer.begin(), buffer.end());
		}
	}

	bool checkAgainstModel(const std::vector<float>& pcm,
	                       const EntryConfig& config, int first_frame,
	                       int scene_channels, int tag = 1)
	{
		for(int i = 0; i < int(pcm.size() / scene_channels); i++)
		{
			for(int c = 0; c < scene_channels; c++)
			{
				const float got = pcm[i * scene_channels + c];
				const float want = expectedSample(
					config, first_frame + i,
					scene_channels == 1 ? 0 : c, scene_channels, tag);

				if(!std::isfinite(got) || std::abs(got - want) > TOLERANCE)
					return false;
			}
		}
		return true;
	}

	std::shared_ptr<aud::Sequence> makeSequence(
		aud::Channels channels = aud::CHANNELS_STEREO)
	{
		aud::Specs specs{ SCENE_RATE, channels };
		return std::make_shared<aud::Sequence>(specs, 24, false);
	}

	std::shared_ptr<TestSound> makeSound(
		int rate = SCENE_RATE,
		aud::Channels channels = aud::CHANNELS_STEREO,
		int length = 16384, int tag = 1)
	{
		aud::Specs specs{ aud::SampleRate(rate), channels };
		return std::make_shared<TestSound>(specs, length, tag);
	}
}

static int phase_halfframe_window()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.000123, 0.0009, 0.0);
	entry->setPlaybackCurve({ {0.0, 1.5}, {0.002, 0.75} });

	auto reader = sequence->createReader();
	auto pcm = readFrames(reader, 96);

	EntryConfig config{ 0.000123, 0.0009, 0.0,
	                    { {0.0, 1.5}, {0.002, 0.75} },
	                    SCENE_RATE, 2, 16384 };

	TASK_CHECK(checkAgainstModel(pcm, config, 0, 2));

	// the half open cuts land on real sample positions: frames strictly
	// before begin*R and at/after end*R are silence
	const int first_active = int(std::ceil(0.000123 * SCENE_RATE));
	const int first_after = int(std::ceil(0.0009 * SCENE_RATE));
	TASK_CHECK(pcm[(first_active - 1) * 2] == 0.0f);
	TASK_CHECK(pcm[first_active * 2] != 0.0f);
	TASK_CHECK(pcm[(first_after - 1) * 2] != 0.0f);
	TASK_CHECK(pcm[first_after * 2] == 0.0f);
	return 0;
}

static int phase_knot_mixed_rates_and_tail()
{
	// mono 22050 Hz source into a stereo 48 kHz scene, knots inside the read.
	// The source is deliberately short so the high rate segment runs past
	// its physical end and the remaining frames are zero padded.
	auto sound = makeSound(22050, aud::CHANNELS_MONO, 256);
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.001);
	entry->setPlaybackCurve({ {0.0, 2.0}, {0.0005, 0.5}, {0.001, 3.0} });

	auto reader = sequence->createReader();
	auto pcm = readFrames(reader, 400);

	EntryConfig config{ 0.0, 1.0, 0.001,
	                    { {0.0, 2.0}, {0.0005, 0.5}, {0.001, 3.0} },
	                    22050, 1, 256 };

	TASK_CHECK(checkAgainstModel(pcm, config, 0, 2));

	int zeros = 0;
	for(float value : pcm)
		if(value == 0.0f)
			zeros++;
	TASK_CHECK(zeros > 0); // the short source is padded with silence
	return 0;
}

static int phase_skip_is_absolute_offset()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.00077, 0.002, 0.00321);
	entry->setPlaybackCurve({ {0.0, 0.5}, {0.001, 2.0}, {0.002, 1.0} });

	auto reader = sequence->createReader();
	auto pcm = readFrames(reader, 120);

	EntryConfig config{ 0.00077, 0.002, 0.00321,
	                    { {0.0, 0.5}, {0.001, 2.0}, {0.002, 1.0} },
	                    SCENE_RATE, 2, 16384 };

	TASK_CHECK(checkAgainstModel(pcm, config, 0, 2));

	// the first active frame already carries the full skip, no per-read
	// restart of the curve
	const int first = int(std::ceil(0.00077 * SCENE_RATE));
	const float want = expectedSample(config, first, 0, 2);
	TASK_CHECK(std::abs(pcm[first * 2] - want) <= TOLERANCE);
	return 0;
}

static int phase_chunk_equivalence()
{
	EntryConfig config{ 0.00011, 0.003, 0.0005,
	                    { {0.0, 2.0}, {0.001, 0.25}, {0.0025, 4.0} },
	                    SCENE_RATE, 2, 16384 };

	auto build = [&]() {
		auto sound = makeSound();
		auto sequence = makeSequence();
		auto entry = sequence->add(sound, config.begin, config.end, config.skip);
		entry->setPlaybackCurve(config.curve);
		return sequence->createReader();
	};

	auto whole = readFrames(build(), 300);

	auto chunked_reader = build();
	std::vector<float> chunked;
	readChunks(chunked_reader, chunked,
	           { 17, 1, 33, 2, 64, 7, 100, 9, 67 });

	TASK_CHECK(chunked.size() == whole.size());
	for(size_t i = 0; i < whole.size(); i++)
		TASK_CHECK(std::abs(whole[i] - chunked[i]) <= TOLERANCE);
	return 0;
}

static int phase_rate_boundaries_accepted()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);

	bool accepted = true;
	try
	{
		entry->setPlaybackCurve({ {0.0, 0.125}, {1.0, 8.0} });
	}
	catch(const std::invalid_argument&)
	{
		accepted = false;
	}
	TASK_CHECK(accepted);
	TASK_CHECK(entry->hasPlaybackCurve());

	auto reader = sequence->createReader();
	auto pcm = readFrames(reader, 64);

	EntryConfig config{ 0.0, 1.0, 0.0,
	                    { {0.0, 0.125}, {1.0, 8.0} },
	                    SCENE_RATE, 2, 16384 };
	TASK_CHECK(checkAgainstModel(pcm, config, 0, 2));
	return 0;
}

static int edit_replace_curve_between_reads()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);
	const std::vector<PlaybackPoint> curve_a{ {0.0, 2.0}, {0.01, 2.0} };
	const std::vector<PlaybackPoint> curve_b{
		{0.0, 1.0}, {0.0005, 3.0}, {0.002, 0.5}
	};
	entry->setPlaybackCurve(curve_a);

	auto reader = sequence->createReader();
	auto first = readFrames(reader, 64);

	entry->setPlaybackCurve(curve_b);
	auto second = readFrames(reader, 64);

	EntryConfig config_a{ 0.0, 1.0, 0.0, curve_a, SCENE_RATE, 2, 16384 };
	EntryConfig config_b{ 0.0, 1.0, 0.0, curve_b, SCENE_RATE, 2, 16384 };

	TASK_CHECK(checkAgainstModel(first, config_a, 0, 2));
	TASK_CHECK(checkAgainstModel(second, config_b, 64, 2));

	// a fresh reader with the new curve must produce the same suffix
	auto sound2 = makeSound();
	auto sequence2 = makeSequence();
	auto entry2 = sequence2->add(sound2, 0.0, 1.0, 0.0);
	entry2->setPlaybackCurve(curve_b);
	auto fresh = sequence2->createReader();
	auto fresh_pcm = readFrames(fresh, 128);
	for(int i = 0; i < 64 * 2; i++)
		TASK_CHECK(std::abs(second[i] - fresh_pcm[64 * 2 + i]) <= TOLERANCE);
	return 0;
}

static int edit_clear_restores_plain_path()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);
	entry->setPlaybackCurve({ {0.0, 2.0}, {0.01, 2.0} });

	auto reader = sequence->createReader();
	readFrames(reader, 64);

	entry->clearPlaybackCurve();
	TASK_CHECK(!entry->hasPlaybackCurve());
	auto tail = readFrames(reader, 64);

	// without a curve the entry plays the source 1:1 at absolute positions
	for(int i = 0; i < 64; i++)
		for(int c = 0; c < 2; c++)
			TASK_CHECK(std::abs(tail[2 * i + c] - fixture::value(64 + i, c))
			           <= TOLERANCE);

	// clearing an entry that never had a curve has no side effects
	auto plain = makeSequence()->add(makeSound(), 0.0, 1.0, 0.0);
	plain->clearPlaybackCurve();
	TASK_CHECK(!plain->hasPlaybackCurve());
	return 0;
}

static int edit_move_between_reads()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);
	entry->setPlaybackCurve({ {0.0, 1.0}, {0.002, 2.5} });

	auto reader = sequence->createReader();
	readFrames(reader, 48);

	entry->move(0.001, 0.002, 0.002);
	auto pcm = readFrames(reader, 96);

	EntryConfig config{ 0.001, 0.002, 0.002,
	                    { {0.0, 1.0}, {0.002, 2.5} },
	                    SCENE_RATE, 2, 16384 };
	TASK_CHECK(checkAgainstModel(pcm, config, 48, 2));

	// a reader created after the move must agree at the same positions
	auto fresh = makeSequence();
	auto sound2 = makeSound();
	auto moved = fresh->add(sound2, 0.001, 0.002, 0.002);
	moved->setPlaybackCurve({ {0.0, 1.0}, {0.002, 2.5} });
	auto fresh_reader = fresh->createReader();
	fresh_reader->seek(48);
	auto fresh_pcm = readFrames(fresh_reader, 96);
	for(size_t i = 0; i < pcm.size(); i++)
		TASK_CHECK(std::abs(pcm[i] - fresh_pcm[i]) <= TOLERANCE);
	return 0;
}

static int edit_set_sound_drops_preread_samples()
{
	auto first = makeSound(SCENE_RATE, aud::CHANNELS_STEREO, 16384, 1);
	auto second = makeSound(SCENE_RATE, aud::CHANNELS_STEREO, 16384, -1);

	auto sequence = makeSequence();
	auto entry = sequence->add(first, 0.0, 1.0, 0.0);
	entry->setPlaybackCurve({ {0.0, 1.5}, {0.01, 1.5} });

	auto reader = sequence->createReader();
	auto before = readFrames(reader, 64);
	TASK_CHECK(before[0] > 0.0f);

	entry->setSound(second);
	auto after = readFrames(reader, 64);

	EntryConfig config{ 0.0, 1.0, 0.0,
	                    { {0.0, 1.5}, {0.01, 1.5} },
	                    SCENE_RATE, 2, 16384 };
	TASK_CHECK(checkAgainstModel(after, config, 64, 2, -1));
	TASK_CHECK(after[0] < 0.0f); // no buffered samples of the old sound
	return 0;
}

static int edit_invalid_curve_keeps_state()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);
	const std::vector<PlaybackPoint> valid{ {0.0, 1.0}, {0.01, 2.0} };
	entry->setPlaybackCurve(valid);

	auto reader = sequence->createReader();
	auto first = readFrames(reader, 32);

	const std::vector<std::vector<PlaybackPoint> > invalid{
		{ {0.0, 1.0} },                                  // too few points
		{ {0.1, 1.0}, {0.2, 1.0} },                     // first time not zero
		{ {0.0, 1.0}, {-0.1, 1.0} },                    // negative time
		{ {0.0, 1.0}, {0.0, 1.0} },                     // not increasing
		{ {0.0, 1.0}, {0.1, 0.1} },                     // rate too low
		{ {0.0, 1.0}, {0.1, 9.0} },                     // rate too high
		{ {0.0, 1.0}, {0.1, std::nan("")} },            // non finite rate
		{ {0.0, 1.0}, {std::nan(""), 1.0} }             // non finite time
	};

	for(const auto& bad : invalid)
	{
		bool threw = false;
		try
		{
			entry->setPlaybackCurve(bad);
		}
		catch(const std::invalid_argument&)
		{
			threw = true;
		}
		TASK_CHECK(threw);
	}

	TASK_CHECK(entry->hasPlaybackCurve());
	auto second = readFrames(reader, 32);
	EntryConfig config{ 0.0, 1.0, 0.0, valid, SCENE_RATE, 2, 16384 };
	TASK_CHECK(checkAgainstModel(first, config, 0, 2));
	TASK_CHECK(checkAgainstModel(second, config, 32, 2));
	return 0;
}

static int edit_seek_suffix_matches_fresh_reader()
{
	const std::vector<PlaybackPoint> curve{
		{0.0, 0.75}, {0.0007, 2.0}, {0.0015, 0.4}
	};

	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0007);
	entry->setPlaybackCurve({ {0.0, 2.0}, {0.01, 2.0} });

	auto reader = sequence->createReader();
	readFrames(reader, 50);
	entry->setPlaybackCurve(curve);
	reader->seek(120);
	auto suffix = readFrames(reader, 80);

	auto sound2 = makeSound();
	auto sequence2 = makeSequence();
	auto entry2 = sequence2->add(sound2, 0.0, 1.0, 0.0007);
	entry2->setPlaybackCurve(curve);
	auto fresh = sequence2->createReader();
	fresh->seek(120);
	auto fresh_suffix = readFrames(fresh, 80);

	for(size_t i = 0; i < suffix.size(); i++)
		TASK_CHECK(std::abs(suffix[i] - fresh_suffix[i]) <= TOLERANCE);
	return 0;
}

static int stream_continuous_budget()
{
	auto sound = makeSound(SCENE_RATE, aud::CHANNELS_STEREO, 16384);
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);
	entry->setPlaybackCurve({ {0.0, 2.0}, {1.0, 2.0} });

	auto reader = sequence->createReader();
	std::vector<float> pcm;
	readChunks(reader, pcm,
	           { 1000, 1000, 1000, 1000, 1000, 1000, 1000, 1000,
	             1000, 1000, 1000, 1000 });

	TASK_CHECK(sound->counters->seeks == 1);             // cold start only
	TASK_CHECK(sound->counters->max_request <= 4096);    // block cap
	TASK_CHECK(sound->counters->reads <= 6);             // sequential fills

	EntryConfig config{ 0.0, 1.0, 0.0,
	                    { {0.0, 2.0}, {1.0, 2.0} },
	                    SCENE_RATE, 2, 16384 };
	TASK_CHECK(checkAgainstModel(pcm, config, 0, 2));
	return 0;
}

static int stream_seek_relocation_budget()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);
	entry->setPlaybackCurve({ {0.0, 1.5}, {0.01, 1.5} });

	auto reader = sequence->createReader();
	readFrames(reader, 200);

	const int seeks_before = sound->counters->seeks;
	reader->seek(500);
	auto pcm = readFrames(reader, 200);

	TASK_CHECK(sound->counters->seeks - seeks_before == 1);
	TASK_CHECK(sound->counters->max_request <= 4096);

	EntryConfig config{ 0.0, 1.0, 0.0,
	                    { {0.0, 1.5}, {0.01, 1.5} },
	                    SCENE_RATE, 2, 16384 };
	TASK_CHECK(checkAgainstModel(pcm, config, 500, 2));
	return 0;
}

static int stream_block_boundary_and_tail()
{
	const int length = 4110;
	auto sound = makeSound(SCENE_RATE, aud::CHANNELS_STEREO, length);
	auto sequence = makeSequence();
	const double skip = 4090.0 / SCENE_RATE;
	auto entry = sequence->add(sound, 0.0, 1.0, skip);
	entry->setPlaybackCurve({ {0.0, 1.0}, {1.0, 1.0} });

	auto reader = sequence->createReader();
	auto pcm = readFrames(reader, 40);

	EntryConfig config{ 0.0, 1.0, skip,
	                    { {0.0, 1.0}, {1.0, 1.0} },
	                    SCENE_RATE, 2, length };
	TASK_CHECK(checkAgainstModel(pcm, config, 0, 2));

	// crossing the 4096 frame block edge and the physical end needs no seek
	TASK_CHECK(sound->counters->seeks == 1);
	TASK_CHECK(sound->counters->max_request <= 4096);

	// every sample past the physical material is zero
	for(int i = length - 4090; i < 40; i++)
		TASK_CHECK(pcm[2 * i] == 0.0f && pcm[2 * i + 1] == 0.0f);
	return 0;
}

static int stream_two_readers_independent()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);
	entry->setPlaybackCurve({ {0.0, 1.25}, {0.001, 0.75}, {0.002, 2.0} });

	EntryConfig config{ 0.0, 1.0, 0.0,
	                    { {0.0, 1.25}, {0.001, 0.75}, {0.002, 2.0} },
	                    SCENE_RATE, 2, 16384 };

	auto first = sequence->createReader();
	auto second = sequence->createReader();

	auto a = readFrames(first, 60);
	auto b = readFrames(second, 30);
	TASK_CHECK(checkAgainstModel(a, config, 0, 2));
	TASK_CHECK(checkAgainstModel(b, config, 0, 2));

	second->seek(100);
	auto b_seeked = readFrames(second, 20);
	TASK_CHECK(checkAgainstModel(b_seeked, config, 100, 2));

	auto a_continued = readFrames(first, 40);
	TASK_CHECK(checkAgainstModel(a_continued, config, 60, 2));
	return 0;
}

static int stream_overlapping_entries_add()
{
	auto sequence = makeSequence();

	auto sound1 = makeSound();
	auto entry1 = sequence->add(sound1, 0.0, 1.0, 0.0);
	entry1->setPlaybackCurve({ {0.0, 2.0}, {0.002, 0.5} });

	auto sound2 = makeSound();
	auto entry2 = sequence->add(sound2, 0.0005, 0.003, 0.001);
	entry2->setPlaybackCurve({ {0.0, 0.5}, {0.001, 1.5}, {0.0025, 3.0} });

	// a plain entry keeps using the ordinary 1:1 path and is added on top
	auto sound3 = makeSound();
	sequence->add(sound3, 0.0, 1.0, 0.0);

	auto reader = sequence->createReader();
	auto pcm = readFrames(reader, 200);

	EntryConfig config1{ 0.0, 1.0, 0.0,
	                     { {0.0, 2.0}, {0.002, 0.5} },
	                     SCENE_RATE, 2, 16384 };
	EntryConfig config2{ 0.0005, 0.003, 0.001,
	                     { {0.0, 0.5}, {0.001, 1.5}, {0.0025, 3.0} },
	                     SCENE_RATE, 2, 16384 };

	for(int i = 0; i < 200; i++)
	{
		for(int c = 0; c < 2; c++)
		{
			const float want = expectedSample(config1, i, c, 2)
			                 + expectedSample(config2, i, c, 2)
			                 + fixture::value(i, c);
			TASK_CHECK(std::abs(pcm[2 * i + c] - want) <= TOLERANCE);
		}
	}
	return 0;
}

static int stream_reader_created_before_curve()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);

	// the reader exists before any curve is installed
	auto reader = sequence->createReader();
	auto plain = readFrames(reader, 32);
	for(int i = 0; i < 32; i++)
		for(int c = 0; c < 2; c++)
			TASK_CHECK(std::abs(plain[2 * i + c] - fixture::value(i, c))
			           <= TOLERANCE);

	const std::vector<PlaybackPoint> curve{
		{0.0, 0.75}, {0.001, 2.5}, {0.002, 1.0}
	};
	entry->setPlaybackCurve(curve);

	// the output cursor does not move: the next frames follow the absolute
	// mapping of the new curve from frame 32
	auto curved = readFrames(reader, 64);
	EntryConfig config{ 0.0, 1.0, 0.0, curve, SCENE_RATE, 2, 16384 };
	TASK_CHECK(checkAgainstModel(curved, config, 32, 2));

	auto sound2 = makeSound();
	auto sequence2 = makeSequence();
	auto entry2 = sequence2->add(sound2, 0.0, 1.0, 0.0);
	entry2->setPlaybackCurve(curve);
	auto fresh = sequence2->createReader();
	fresh->seek(32);
	auto fresh_suffix = readFrames(fresh, 64);
	for(size_t i = 0; i < curved.size(); i++)
		TASK_CHECK(std::abs(curved[i] - fresh_suffix[i]) <= TOLERANCE);
	return 0;
}

static int stream_extreme_source_rates()
{
	const std::vector<PlaybackPoint> curve{
		{0.0, 0.5}, {0.001, 2.0}, {0.002, 4.0}
	};

	// 8 kHz mono source into the 48 kHz stereo scene
	auto low = makeSound(8000, aud::CHANNELS_MONO, 8192);
	auto low_sequence = makeSequence();
	auto low_entry = low_sequence->add(low, 0.0, 1.0, 0.0);
	low_entry->setPlaybackCurve(curve);
	auto low_pcm = readFrames(low_sequence->createReader(), 128);
	EntryConfig low_config{ 0.0, 1.0, 0.0, curve, 8000, 1, 8192 };
	TASK_CHECK(checkAgainstModel(low_pcm, low_config, 0, 2));

	// 192 kHz stereo source into the 48 kHz stereo scene
	auto high = makeSound(192000, aud::CHANNELS_STEREO, 32768);
	auto high_sequence = makeSequence();
	auto high_entry = high_sequence->add(high, 0.0, 1.0, 0.0);
	high_entry->setPlaybackCurve(curve);
	auto high_pcm = readFrames(high_sequence->createReader(), 200);
	EntryConfig high_config{ 0.0, 1.0, 0.0, curve, 192000, 2, 32768 };
	TASK_CHECK(checkAgainstModel(high_pcm, high_config, 0, 2));
	TASK_CHECK(high->counters->max_request <= 4096);
	return 0;
}

static int edit_null_sound_is_silent_then_recovers()
{
	auto sound = makeSound();
	auto sequence = makeSequence();
	auto entry = sequence->add(sound, 0.0, 1.0, 0.0);
	entry->setPlaybackCurve({ {0.0, 1.5}, {0.01, 1.5} });

	auto reader = sequence->createReader();
	readFrames(reader, 32);

	entry->setSound(nullptr);
	auto silent = readFrames(reader, 32);
	for(float value : silent)
		TASK_CHECK(value == 0.0f);

	// a new sound resumes at the unchanged absolute mapping, no stale data
	auto replacement = makeSound(SCENE_RATE, aud::CHANNELS_STEREO, 16384, -1);
	entry->setSound(replacement);
	auto recovered = readFrames(reader, 64);
	EntryConfig config{ 0.0, 1.0, 0.0,
	                    { {0.0, 1.5}, {0.01, 1.5} },
	                    SCENE_RATE, 2, 16384 };
	TASK_CHECK(checkAgainstModel(recovered, config, 64, 2, -1));
	return 0;
}

const struct task_case task_cases[] = {
	{ "phase", "halfframe_window", phase_halfframe_window },
	{ "phase", "knot_mixed_rates_tail", phase_knot_mixed_rates_and_tail },
	{ "phase", "skip_absolute_offset", phase_skip_is_absolute_offset },
	{ "phase", "chunk_equivalence", phase_chunk_equivalence },
	{ "phase", "rate_boundaries", phase_rate_boundaries_accepted },

	{ "live_edits", "replace_curve", edit_replace_curve_between_reads },
	{ "live_edits", "clear_restores_plain", edit_clear_restores_plain_path },
	{ "live_edits", "move_entry", edit_move_between_reads },
	{ "live_edits", "set_sound", edit_set_sound_drops_preread_samples },
	{ "live_edits", "null_sound", edit_null_sound_is_silent_then_recovers },
	{ "live_edits", "invalid_keeps_state", edit_invalid_curve_keeps_state },
	{ "live_edits", "seek_suffix", edit_seek_suffix_matches_fresh_reader },

	{ "streaming", "continuous_budget", stream_continuous_budget },
	{ "streaming", "seek_budget", stream_seek_relocation_budget },
	{ "streaming", "block_boundary_tail", stream_block_boundary_and_tail },
	{ "streaming", "two_readers", stream_two_readers_independent },
	{ "streaming", "overlapping_entries", stream_overlapping_entries_add },
	{ "streaming", "reader_before_curve", stream_reader_created_before_curve },
	{ "streaming", "extreme_source_rates", stream_extreme_source_rates },
};

const size_t task_case_count =
	sizeof(task_cases) / sizeof(task_cases[0]);
