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

#include "sequence/SequenceReader.h"
#include "sequence/SequenceData.h"
#include "sequence/SequenceEntry.h"
#include "Exception.h"
#include "SequenceHandle.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <cmath>

AUD_NAMESPACE_BEGIN

std::shared_ptr<IReader> createPlaybackEntryReader(std::shared_ptr<SequenceEntry> entry, Specs specs);

SequenceReader::SequenceReader(std::shared_ptr<SequenceData> sequence, ResampleQuality quality) :
	m_position(0), m_device(sequence->m_specs), m_sequence(sequence), m_status(0), m_entry_status(0)
{
	m_device.setQuality(quality);
}

SequenceReader::~SequenceReader()
{
}

bool SequenceReader::isSeekable() const
{
	return true;
}

void SequenceReader::seek(int position)
{
	if(position < 0)
		return;

	m_position = position;

	for(auto& handle : m_handles)
	{
		handle->seek(position / (double)m_sequence->m_specs.rate);
	}

	for(auto& curved : m_curve_readers)
	{
		curved.second->seek(position);
	}
}

int SequenceReader::getLength() const
{
	return -1;
}

int SequenceReader::getPosition() const
{
	return m_position;
}

Specs SequenceReader::getSpecs() const
{
	return m_sequence->m_specs;
}

void SequenceReader::updateCurveReaders()
{
	std::list<std::pair<int, std::shared_ptr<IReader> > > readers;

	auto hit = m_curve_readers.begin();

	for(auto& entry : m_sequence->m_entries)
	{
		bool curved = false;
		int id = entry->getID();

		{
			std::lock_guard<ILockable> lock(*entry);
			curved = entry->hasPlaybackCurve();
		}

		// readers are kept ordered by entry id, mirroring the handle list
		while(hit != m_curve_readers.end() && hit->first < id)
			hit++;

		if(!curved)
			continue;

		if(hit != m_curve_readers.end() && hit->first == id)
		{
			readers.push_back(*hit);
			hit++;
			continue;
		}

		try
		{
			std::shared_ptr<IReader> reader =
				createPlaybackEntryReader(entry, m_sequence->m_specs);
			reader->seek(m_position);
			readers.emplace_back(id, reader);
		}
		catch(Exception&)
		{
			// unreadable sound: skip until it becomes readable again
		}
	}

	m_curve_readers = readers;
}

void SequenceReader::mixCurveReaders(sample_t* buffer, int pos, int length)
{
	if(m_curve_readers.empty())
		return;

	const int channels = int(m_sequence->m_specs.channels);
	m_curve_buffer.assureSize((long long)length * channels * sizeof(sample_t));
	sample_t* temp = m_curve_buffer.getBuffer();

	for(auto& curved : m_curve_readers)
	{
		std::memset(temp, 0, (long long)length * channels * sizeof(sample_t));

		int got = length;
		bool eos = false;
		curved.second->read(got, eos, temp);

		for(int i = 0; i < got; i++)
			for(int c = 0; c < channels; c++)
				buffer[(pos + i) * channels + c] += temp[i * channels + c];
	}
}

void SequenceReader::read(int& length, bool& eos, sample_t* buffer)
{
	std::lock_guard<ILockable> lock(*m_sequence);

	if(m_sequence->m_status != m_status)
	{
		m_device.changeSpecs(m_sequence->m_specs);
		m_device.setSpeedOfSound(m_sequence->m_speed_of_sound);
		m_device.setDistanceModel(m_sequence->m_distance_model);
		m_device.setDopplerFactor(m_sequence->m_doppler_factor);

		m_status = m_sequence->m_status;
	}

	if(m_sequence->m_entry_status != m_entry_status)
	{
		std::list<std::shared_ptr<SequenceHandle> > handles;

		auto hit = m_handles.begin();
		auto eit = m_sequence->m_entries.begin();

		int result;
		std::shared_ptr<SequenceHandle> handle;

		while(hit != m_handles.end() && eit != m_sequence->m_entries.end())
		{
			handle = *hit;
			std::shared_ptr<SequenceEntry> entry = *eit;

			result = handle->compare(entry);

			if(result < 0)
			{
				try
				{
					handle = std::shared_ptr<SequenceHandle>(new SequenceHandle(entry, m_device));
					handles.push_back(handle);
				}
				catch(Exception&)
				{
				}
				eit++;
			}
			else if(result == 0)
			{
				handles.push_back(handle);
				hit++;
				eit++;
			}
			else
			{
				handle->stop();
				hit++;
			}
		}

		while(hit != m_handles.end())
		{
			(*hit)->stop();
			hit++;
		}

		while(eit != m_sequence->m_entries.end())
		{
			try
			{
				handle = std::shared_ptr<SequenceHandle>(new SequenceHandle(*eit, m_device));
				handles.push_back(handle);
			}
			catch(Exception&)
			{
			}
			eit++;
		}

		m_handles = handles;

		m_entry_status = m_sequence->m_entry_status;
	}

	// curved entries can appear, disappear or change without touching the
	// entry list status, so their readers are reconciled on every read
	updateCurveReaders();

	Specs specs = m_sequence->m_specs;
	int pos = 0;
	double time = double(m_position) / double(specs.rate);
	float volume, frame;
	int len, cfra;
	Vector3 v, v2;
	Quaternion q;

	while(pos < length)
	{
		frame = time * m_sequence->m_fps;
		cfra = int(std::floor(frame));

		len = int(std::ceil((cfra + 1) / m_sequence->m_fps * specs.rate)) - m_position - pos;
		len = std::min(length - pos, len);
		len = std::max(len, 1);

		for(auto& handle : m_handles)
		{
			handle->update(time, frame, m_sequence->m_fps);
		}

		m_sequence->m_volume.read(frame, &volume);
		if(m_sequence->m_muted)
			volume = 0.0f;
		m_device.setVolume(volume);

		m_sequence->m_orientation.read(frame, q.get());
		m_device.setListenerOrientation(q);
		m_sequence->m_location.read(frame, v.get());
		m_device.setListenerLocation(v);
		m_sequence->m_location.read(frame + 1, v2.get());
		v2 -= v;
		m_device.setListenerVelocity(v2 * m_sequence->m_fps);

		m_device.read(reinterpret_cast<data_t*>(buffer + specs.channels * pos), len);

		// curved entries bypass the read device and are added directly so
		// their sample accurate mapping is preserved
		mixCurveReaders(buffer, pos, len);

		pos += len;
		time += double(len) / double(specs.rate);
	}

	m_position += length;

	eos = false;
}

AUD_NAMESPACE_END
