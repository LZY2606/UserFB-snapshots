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

#include "sequence/PlaybackCurve.h"
#include "sequence/SequenceEntry.h"
#include "sequence/SequenceData.h"
#include "IReader.h"
#include "ISound.h"
#include "Exception.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

AUD_NAMESPACE_BEGIN

namespace
{
	/// Lowest and highest allowed local playback speed.
	const double PLAYBACK_RATE_MIN = 0.125;
	const double PLAYBACK_RATE_MAX = 8.0;

	/// Maximum number of source frames requested from the sound per call.
	const int PLAYBACK_BLOCK_SIZE = 4096;

	/**
	 * Validates a playback curve and throws std::invalid_argument without
	 * touching any state if a constraint is violated.
	 */
	void validatePlaybackCurve(const std::vector<PlaybackPoint>& curve)
	{
		if(curve.size() < 2)
			throw std::invalid_argument("Playback curve needs at least two points.");

		if(!std::isfinite(curve[0].time) || curve[0].time != 0.0)
			throw std::invalid_argument("Playback curve must start at time 0.");

		double previous_time = 0.0;

		for(size_t i = 0; i < curve.size(); i++)
		{
			const PlaybackPoint& point = curve[i];

			if(!std::isfinite(point.time) || point.time < 0.0)
				throw std::invalid_argument("Playback curve times must be finite and non negative.");

			if(i > 0 && point.time <= previous_time)
				throw std::invalid_argument("Playback curve times must be strictly increasing.");

			if(!std::isfinite(point.rate) ||
			   point.rate < PLAYBACK_RATE_MIN || point.rate > PLAYBACK_RATE_MAX)
			{
				throw std::invalid_argument("Playback curve rates must be finite within [0.125, 8].");
			}

			previous_time = point.time;
		}
	}

	/**
	 * Integrates the curve rate from 0 to u, where u is the local curve time
	 * (seconds relative to the entry begin). The rate is linearly
	 * interpolated between points and held at the last rate afterwards.
	 */
	double integrateRate(const std::vector<PlaybackPoint>& curve, double u)
	{
		if(u <= 0.0)
			return 0.0;

		double accumulated = 0.0;
		double previous_time = curve[0].time;
		double previous_rate = curve[0].rate;

		for(size_t i = 1; i < curve.size(); i++)
		{
			const double time = curve[i].time;
			const double rate = curve[i].rate;

			if(u <= time)
			{
				const double duration = u - previous_time;
				const double span = time - previous_time;
				const double rate_at_u = previous_rate + (rate - previous_rate) * (duration / span);
				return accumulated + 0.5 * (previous_rate + rate_at_u) * duration;
			}

			accumulated += 0.5 * (previous_rate + rate) * (time - previous_time);
			previous_time = time;
			previous_rate = rate;
		}

		return accumulated + previous_rate * (u - previous_time);
	}
}

/**
 * Reader for one SequenceEntry with a local playback speed curve.
 * All time mapping is evaluated per output sample, so the half open entry
 * interval and speed ramps land on real sample positions instead of being
 * quantized to animation frames. The reader keeps at most one fixed size
 * block of source PCM and pulls the sound sequentially.
 */
class PlaybackEntryReader : public IReader
{
	private:
		/// The sequenced entry this reader renders.
		std::shared_ptr<SequenceEntry> m_entry;

		/// Output specification of the scene.
		Specs m_specs;

		/// The underlying source reader.
		std::shared_ptr<IReader> m_reader;

		/// Source channel count and rate.
		int m_source_channels;
		double m_source_rate;

		/// Physical source length in frames, INT_MAX if unknown.
		int m_source_length;

		/// Snapshot of the entry state used for the current mapping.
		std::vector<PlaybackPoint> m_curve;
		double m_begin;
		double m_end;
		double m_skip;
		bool m_muted;
		int m_curve_status;
		int m_sound_status;
		int m_pos_status;

		/// Absolute output frame position of the next sample.
		int m_position;

		/// Fixed size working block of source frames, frame m_src_pos first.
		std::vector<sample_t> m_block;
		int m_src_pos;
		int m_block_size;
		bool m_reader_eos;

		/// Whether a physical source reader currently exists.
		bool m_have_reader;

		// delete copy constructor and operator=
		PlaybackEntryReader(const PlaybackEntryReader&) = delete;
		PlaybackEntryReader& operator=(const PlaybackEntryReader&) = delete;

		/**
		 * Drops all buffered source data so the next sample pulls a fresh
		 * stream at its absolute source position.
		 */
		void invalidateBlock()
		{
			m_block_size = 0;
			m_reader_eos = false;
			m_src_pos = 0;
		}

		/**
		 * Fills the working block once with at most PLAYBACK_BLOCK_SIZE
		 * frames from the current source position.
		 */
		void fillBlock()
		{
			int length = std::min(PLAYBACK_BLOCK_SIZE, m_source_length - m_src_pos);
			if(length <= 0)
			{
				m_reader_eos = true;
				return;
			}

			bool eos = false;
			m_reader->read(length, eos, m_block.data());
			m_block_size = length;
			m_reader_eos = eos || length == 0;
		}

		/**
		 * Makes source frame frame available in the working block. Backward
		 * jumps and cold starts relocate the source once, forward movement is
		 * served sequentially so continuous playback never seeks per sample.
		 */
		void ensureFrame(int frame)
		{
			if(frame < 0)
				return;

			if(frame >= m_source_length)
				return;

			if(m_block_size > 0 &&
			   frame >= m_src_pos && frame < m_src_pos + m_block_size)
				return;

			if(m_block_size == 0 || frame < m_src_pos ||
			   (m_reader_eos && frame > m_src_pos + m_block_size))
			{
				// discontinuity or cold start: one relocation
				m_reader->seek(frame);
				m_src_pos = frame;
				m_block_size = 0;
				m_reader_eos = false;
				fillBlock();
				return;
			}

			// forward movement: keep pulling sequentially until the frame is
			// covered or the source is exhausted
			while(!m_reader_eos &&
				  (frame < m_src_pos || frame >= m_src_pos + m_block_size))
			{
				m_src_pos += m_block_size;
				m_block_size = 0;
				fillBlock();
			}
		}

		/**
		 * Reads one source sample with zero padding outside the material.
		 */
		sample_t sourceSample(int frame, int channel)
		{
			if(frame < 0 || frame >= m_source_length)
				return 0.0f;

			ensureFrame(frame);

			if(frame < m_src_pos || frame >= m_src_pos + m_block_size)
				return 0.0f;

			return m_block[(frame - m_src_pos) * m_source_channels + channel];
		}

		/**
		 * Re-snapshots the entry state and recreates the source reader after
		 * a sound replacement. Invalid input never reaches this reader as the
		 * entry refuses such curves.
		 */
		void refresh()
		{
			std::lock_guard<ILockable> lock(*m_entry);

			const bool sound_changed = m_sound_status != m_entry->m_sound_status;
			const bool pos_changed = m_pos_status != m_entry->m_pos_status;
			const bool curve_changed = m_curve_status != m_entry->m_curve_status;

			if(!sound_changed && !pos_changed && !curve_changed)
				return;

			if(sound_changed)
			{
				if(m_entry->m_sound)
				{
					std::shared_ptr<IReader> reader = m_entry->m_sound->createReader();
					Specs specs = reader->getSpecs();
					m_reader = reader;
					m_source_channels = int(specs.channels);
					m_source_rate = specs.rate;
					const int length = m_reader->getLength();
					m_source_length = length < 0 ? std::numeric_limits<int>::max() : length;
					m_block.assign(PLAYBACK_BLOCK_SIZE * m_source_channels, 0.0f);
					m_have_reader = true;
				}
				else
				{
					// no sound at the moment: stay silent until one is set
					m_reader.reset();
					m_source_length = 0;
					m_have_reader = false;
				}
			}

			m_curve = m_entry->m_playback_curve;
			m_begin = m_entry->m_begin;
			m_end = m_entry->m_end;
			m_skip = m_entry->m_skip;
			m_muted = m_entry->m_muted;
			m_sound_status = m_entry->m_sound_status;
			m_pos_status = m_entry->m_pos_status;
			m_curve_status = m_entry->m_curve_status;

			invalidateBlock();
		}

	public:
		PlaybackEntryReader(std::shared_ptr<SequenceEntry> entry, Specs specs) :
			m_entry(entry),
			m_specs(specs),
			m_begin(0.0),
			m_end(0.0),
			m_skip(0.0),
			m_muted(false),
			m_curve_status(0),
			m_sound_status(0),
			m_pos_status(0),
			m_position(0),
			m_src_pos(0),
			m_block_size(0),
			m_reader_eos(false),
			m_have_reader(false)
		{
			std::lock_guard<ILockable> lock(*m_entry);

			if(!m_entry->m_sound)
				AUD_THROW(StateException, "Entry without sound cannot create a reader.");

			m_reader = m_entry->m_sound->createReader();
			Specs source_specs = m_reader->getSpecs();
			m_source_channels = int(source_specs.channels);
			m_source_rate = source_specs.rate;
			const int length = m_reader->getLength();
			m_source_length = length < 0 ? std::numeric_limits<int>::max() : length;

			m_block.assign(PLAYBACK_BLOCK_SIZE * m_source_channels, 0.0f);
			m_have_reader = true;
			m_curve = m_entry->m_playback_curve;
			m_begin = m_entry->m_begin;
			m_end = m_entry->m_end;
			m_skip = m_entry->m_skip;
			m_muted = m_entry->m_muted;
			m_curve_status = m_entry->m_curve_status;
			m_sound_status = m_entry->m_sound_status;
			m_pos_status = m_entry->m_pos_status;
		}

		virtual bool isSeekable() const
		{
			return true;
		}

		virtual void seek(int position)
		{
			if(position < 0)
				return;

			m_position = position;
			invalidateBlock();
		}

		virtual int getLength() const
		{
			return -1;
		}

		virtual int getPosition() const
		{
			return m_position;
		}

		virtual Specs getSpecs() const
		{
			return m_specs;
		}

		virtual void read(int& length, bool& eos, sample_t* buffer)
		{
			refresh();

			const int output_channels = int(m_specs.channels);

			if(!m_have_reader)
			{
				for(int i = 0; i < length; i++)
					for(int c = 0; c < output_channels; c++)
						buffer[i * output_channels + c] = 0.0f;

				m_position += length;
				eos = false;
				return;
			}

			const double begin_frame = m_begin * double(m_specs.rate);
			const double end_frame = m_end * double(m_specs.rate);

			for(int i = 0; i < length; i++)
			{
				const int n = m_position + i;
				sample_t* out = buffer + i * output_channels;

				for(int c = 0; c < output_channels; c++)
					out[c] = 0.0f;

				const bool active = !m_muted &&
					double(n) >= begin_frame && double(n) < end_frame;

				if(!active)
					continue;

				const double local_time = double(n) / double(m_specs.rate) - m_begin;
				const double source_second = m_skip + integrateRate(m_curve, local_time);
				const double source_frame = source_second * m_source_rate;

				const int frame0 = int(std::floor(source_frame));
				const double fraction = source_frame - double(frame0);
				const int frame1 = frame0 + 1;

				if(m_source_channels == output_channels)
				{
					for(int c = 0; c < output_channels; c++)
					{
						const sample_t low = sourceSample(frame0, c);
						const sample_t high = sourceSample(frame1, c);
						out[c] = low + sample_t(fraction) * (high - low);
					}
				}
				else if(m_source_channels == 1 && output_channels == 2)
				{
					const sample_t low = sourceSample(frame0, 0);
					const sample_t high = sourceSample(frame1, 0);
					const sample_t value = low + sample_t(fraction) * (high - low);
					out[0] = value;
					out[1] = value;
				}
				else if(m_source_channels == 2 && output_channels == 1)
				{
					const sample_t low = 0.5f * (sourceSample(frame0, 0) + sourceSample(frame0, 1));
					const sample_t high = 0.5f * (sourceSample(frame1, 0) + sourceSample(frame1, 1));
					out[0] = low + sample_t(fraction) * (high - low);
				}
			}

			m_position += length;
			eos = false;
		}
};

void SequenceEntry::setPlaybackCurve(const std::vector<PlaybackPoint>& curve)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);

	// validate before touching anything so the old curve and state survive
	validatePlaybackCurve(curve);

	m_playback_curve = curve;
	m_curve_status++;
}

void SequenceEntry::clearPlaybackCurve()
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);

	if(m_playback_curve.empty())
		return;

	m_playback_curve.clear();
	m_curve_status++;
}

bool SequenceEntry::hasPlaybackCurve() const
{
	return !m_playback_curve.empty();
}

std::shared_ptr<IReader> createPlaybackEntryReader(std::shared_ptr<SequenceEntry> entry, Specs specs)
{
	return std::shared_ptr<IReader>(new PlaybackEntryReader(entry, specs));
}

AUD_NAMESPACE_END
