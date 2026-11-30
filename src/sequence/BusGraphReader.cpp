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

#include "BusGraphReader.h"
#include "ISound.h"
#include "sequence/SequenceData.h"
#include "sequence/SequenceEntry.h"
#include "Exception.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

AUD_NAMESPACE_BEGIN

BusGraphReader::CompiledGraph::CompiledGraph() :
	buses(1),
	channels(1)
{
}

BusGraphReader::Handle::Handle() :
	volume_property(nullptr),
	panning_property(nullptr),
	source_channels(CHANNELS_INVALID),
	sound_status(-1),
	pos_status(-1),
	begin(0),
	end(-1),
	skip(0),
	next_local(0),
	source_end(-1),
	block_begin(0),
	block_end(0),
	muted(false),
	valid(false)
{
}

BusGraphReader::BusGraphReader(std::shared_ptr<SequenceData> sequence, ResampleQuality) :
	m_sequence(sequence),
	m_position(0),
	m_bus_status(-1),
	m_entry_status(-1),
	m_specs_seen(sequence->getSpecs())
{
	m_graph.channels = m_specs_seen.channels;
	m_pending.resize(RING_SIZE);
}

BusGraphReader::~BusGraphReader()
{
}

bool BusGraphReader::isSeekable() const
{
	return true;
}

void BusGraphReader::buildReader(Handle& handle)
{
	handle.reader.reset();
	handle.source_channels = CHANNELS_INVALID;
	handle.sound_status = handle.entry->m_sound_status;
	handle.next_local = 0;
	handle.source_end = -1;
	handle.block_begin = 0;
	handle.block_end = 0;
	handle.valid = false;

	std::shared_ptr<ISound> sound = handle.entry->getSound();

	if(!sound)
		return;

	try
	{
		handle.reader = sound->createReader();
	}
	catch(Exception&)
	{
		handle.reader.reset();
		return;
	}

	if(!handle.reader)
		return;

	Specs specs = handle.reader->getSpecs();

	// The supported scope is mono and stereo sources at the scene rate.
	if(specs.channels != CHANNELS_MONO && specs.channels != CHANNELS_STEREO)
	{
		handle.reader.reset();
		return;
	}

	handle.source_channels = specs.channels;
	handle.source_end = handle.reader->getLength();
	handle.valid = true;
}

bool BusGraphReader::syncConfig()
{
	BusGraph graph;

	{
		std::lock_guard<ILockable> lock(*m_sequence);

		if(m_sequence->m_bus_status == m_bus_status)
			return false;

		graph = m_sequence->m_bus_graph;
		m_bus_status = m_sequence->m_bus_status;
	}

	m_graph.buses = graph.buses;
	m_graph.channels = m_specs_seen.channels;
	m_graph.output = graph.output;
	m_graph.zero.assign(graph.buses, std::vector<std::pair<unsigned, float> >());
	m_graph.positive.assign(graph.buses, std::vector<CompiledGraph::Post>());
	m_graph.topo.assign(graph.buses, 0);

	std::vector<unsigned> indegree(graph.buses, 0);

	for(const BusEdge& edge : graph.edges)
	{
		if(edge.delay == 0)
		{
			m_graph.zero[edge.from].push_back(std::make_pair(edge.to, edge.gain));
			indegree[edge.to]++;
		}
		else
		{
			CompiledGraph::Post post;
			post.to = edge.to;
			post.delay = edge.delay;
			post.gain = edge.gain;
			m_graph.positive[edge.from].push_back(post);
		}
	}

	std::vector<unsigned> stack;

	for(unsigned bus = 0; bus < graph.buses; bus++)
		if(indegree[bus] == 0)
			stack.push_back(bus);

	unsigned index = 0;

	while(!stack.empty())
	{
		unsigned bus = stack.back();
		stack.pop_back();
		m_graph.topo[index++] = bus;

		for(const auto& link : m_graph.zero[bus])
			if(--indegree[link.first] == 0)
				stack.push_back(link.first);
	}

	// Shrinking the bus count immediately invalidates every posted
	// contribution whose target bus no longer exists. Everything else keeps
	// its exact value and arrival frame. Widening again never revives them.
	for(auto& slot : m_pending)
	{
		auto out = slot.begin();

		for(auto it = slot.begin(); it != slot.end(); ++it)
		{
			if(it->bus < m_graph.buses)
			{
				*out = *it;
				++out;
			}
		}

		slot.erase(out, slot.end());
	}

	return true;
}

void BusGraphReader::syncEntries()
{
	std::lock_guard<ILockable> lock(*m_sequence);

	if(m_sequence->m_entry_status != m_entry_status)
	{
		m_entry_status = m_sequence->m_entry_status;

		std::vector<std::shared_ptr<Handle> > handles;

		auto hit = m_handles.begin();
		auto eit = m_sequence->m_entries.begin();

		while(hit != m_handles.end() && eit != m_sequence->m_entries.end())
		{
			std::shared_ptr<Handle> handle = *hit;

			if(handle->entry->getID() < (*eit)->getID())
				++hit;
			else if(handle->entry->getID() == (*eit)->getID())
			{
				handles.push_back(handle);
				++hit;
				++eit;
			}
			else
			{
				handles.push_back(std::shared_ptr<Handle>(new Handle()));
				handles.back()->entry = *eit;
				++eit;
			}
		}

		while(eit != m_sequence->m_entries.end())
		{
			handles.push_back(std::shared_ptr<Handle>(new Handle()));
			handles.back()->entry = *eit;
			++eit;
		}

		m_handles = handles;
	}

	// Snapshot the editable entry state at the start of the read. Everything
	// here affects new input only; posted contributions are never touched.
	for(auto& handle : m_handles)
	{
		SequenceEntry& entry = *handle->entry;

		handle->sends = entry.getBusSends();
		handle->muted = entry.isMuted();
		handle->volume_property = entry.getAnimProperty(AP_VOLUME);
		handle->panning_property = entry.getAnimProperty(AP_PANNING);
		handle->begin = entry.m_begin;
		handle->end = entry.m_end;
		handle->skip = entry.m_skip;

		if(!handle->reader || handle->sound_status != entry.m_sound_status)
			buildReader(*handle);

		if(handle->pos_status != entry.m_pos_status)
		{
			handle->pos_status = entry.m_pos_status;
			handle->next_local = 0;
			handle->block_begin = 0;
			handle->block_end = 0;

			if(handle->reader)
			{
				try
				{
					handle->reader->seek(0);
				}
				catch(Exception&)
				{
				}
			}
		}
	}
}

void BusGraphReader::syncSpecs()
{
	Specs specs;

	{
		std::lock_guard<ILockable> lock(*m_sequence);

		if(AUD_COMPARE_SPECS(m_sequence->m_specs, m_specs_seen))
			return;

		specs = m_sequence->m_specs;
		m_specs_seen = specs;
	}

	m_graph.channels = specs.channels;

	for(auto& handle : m_handles)
		buildReader(*handle);
}

void BusGraphReader::prepareBlock(int64_t base, int count)
{
	const int64_t rate = static_cast<int64_t>(std::llround(m_specs_seen.rate));

	for(auto& h : m_handles)
	{
		Handle& handle = *h;

		handle.block_begin = 0;
		handle.block_end = 0;

		if(!handle.valid)
			continue;

		// begin/end/skip are specified on output frame boundaries, so the
		// half open interval [begin, end) maps directly onto audio frames.
		int64_t begin_frame = static_cast<int64_t>(std::llround(handle.begin * rate));
		int64_t end_frame = handle.end < 0 ? std::numeric_limits<int64_t>::max() : static_cast<int64_t>(std::llround(handle.end * rate));
		int64_t skip_frame = static_cast<int64_t>(std::llround(handle.skip * rate));

		if(skip_frame < 0)
			skip_frame = 0;

		int64_t f0 = std::max(base, begin_frame);
		int64_t f1 = std::min(base + count, end_frame);

		if(f1 <= f0)
			continue;

		int64_t wanted = skip_frame + (f0 - begin_frame);

		if(handle.source_end >= 0)
		{
			if(wanted >= handle.source_end)
				continue;

			if(f1 - f0 > handle.source_end - wanted)
				f1 = f0 + (handle.source_end - wanted);
		}

		if(f1 <= f0)
			continue;

		if(handle.next_local != wanted)
		{
			try
			{
				handle.reader->seek(static_cast<int>(wanted));
			}
			catch(Exception&)
			{
				handle.valid = false;
				continue;
			}

			handle.next_local = wanted;
		}

		handle.buffer.assign(static_cast<size_t>(f1 - f0) * handle.source_channels, 0);

		sample_t* target = handle.buffer.data();
		int remaining = static_cast<int>(f1 - f0);

		while(remaining > 0)
		{
			int length = remaining;
			bool eos = false;

			try
			{
				handle.reader->read(length, eos, target);
			}
			catch(Exception&)
			{
				length = 0;
				eos = true;
			}

			if(length > 0)
			{
				handle.next_local += length;
				target += static_cast<size_t>(length) * handle.source_channels;
				remaining -= length;
			}

			if(eos || length <= 0)
			{
				if(handle.source_end < 0 || handle.next_local < handle.source_end)
					handle.source_end = handle.next_local;
				break;
			}
		}

		int64_t produced = (f1 - f0) - remaining;

		if(produced <= 0)
			continue;

		handle.block_begin = f0 - base;
		handle.block_end = f0 - base + produced;
	}
}

void BusGraphReader::renderBlock(int64_t base, int count, sample_t* buffer)
{
	const unsigned buses = m_graph.buses;
	const unsigned channels = m_specs_seen.channels;
	const double frame_scale = static_cast<double>(m_sequence->m_fps) / m_specs_seen.rate;

	const size_t width = static_cast<size_t>(buses) * channels;
	std::vector<float> input(width);
	std::vector<float> bus(width);

	for(int i = 0; i < count; i++)
	{
		const int64_t frame = base + i;

		std::fill(input.begin(), input.end(), 0.0f);

		for(auto& h : m_handles)
		{
			Handle& handle = *h;

			if(handle.block_end <= handle.block_begin)
				continue;

			if(frame < base + handle.block_begin || frame >= base + handle.block_end)
				continue;

			size_t index = static_cast<size_t>(frame - base - handle.block_begin) * handle.source_channels;

			float left;
			float right;

			if(handle.source_channels == CHANNELS_MONO)
			{
				float value = handle.buffer[index];

				if(channels == CHANNELS_MONO)
				{
					left = value;
					right = 0.0f;
				}
				else
				{
					// Constant power panning with the same stereo basis as
					// ChannelMapperReader. The default pan is centred.
					float pan = handle.panning_property ? handle.panning_property->readSingle(static_cast<float>(frame) * static_cast<float>(frame_scale)) : 0.0f;
					pan = std::max(-1.0f, std::min(1.0f, pan));
					float angle = 0.5f * pan * static_cast<float>(M_PI);
					left = value * std::cos(0.25f * static_cast<float>(M_PI) + 0.5f * angle);
					right = value * std::cos(0.25f * static_cast<float>(M_PI) - 0.5f * angle);
				}
			}
			else
			{
				left = handle.buffer[index];
				right = handle.buffer[index + 1];

				if(channels == CHANNELS_MONO)
				{
					// Stereo to mono sums both channels.
					left += right;
					right = 0.0f;
				}
			}

			float volume = handle.volume_property ? handle.volume_property->readSingle(static_cast<float>(frame) * static_cast<float>(frame_scale)) : 1.0f;

			if(handle.muted)
				volume = 0.0f;

			left *= volume;
			right *= volume;

			for(const BusSend& send : handle.sends)
			{
				input[static_cast<size_t>(send.bus) * channels] += left * send.gain;

				if(channels > 1)
					input[static_cast<size_t>(send.bus) * channels + 1] += right * send.gain;
			}
		}

		// Contributions posted by earlier frames arrive now.
		std::vector<Arrival>& slot = m_pending[static_cast<size_t>(frame) % RING_SIZE];

		for(const Arrival& arrival : slot)
		{
			input[static_cast<size_t>(arrival.bus) * channels] += arrival.l;

			if(channels > 1)
				input[static_cast<size_t>(arrival.bus) * channels + 1] += arrival.r;
		}

		slot.clear();

		bus = input;

		// Zero delay edges in topological order: a bus value is final before
		// it feeds its targets, so a zero delay diamond sums cleanly.
		for(unsigned order = 0; order < buses; order++)
		{
			unsigned source = m_graph.topo[order];
			float value_l = bus[static_cast<size_t>(source) * channels];
			float value_r = channels > 1 ? bus[static_cast<size_t>(source) * channels + 1] : 0.0f;

			for(const auto& link : m_graph.zero[source])
			{
				float gain = link.second;
				bus[static_cast<size_t>(link.first) * channels] += value_l * gain;

				if(channels > 1)
					bus[static_cast<size_t>(link.first) * channels + 1] += value_r * gain;
			}
		}

		// Positive delay edges use the final bus value of this frame and post
		// an immutable contribution at its arrival frame.
		for(unsigned source = 0; source < buses; source++)
		{
			if(m_graph.positive[source].empty())
				continue;

			float value_l = bus[static_cast<size_t>(source) * channels];
			float value_r = channels > 1 ? bus[static_cast<size_t>(source) * channels + 1] : value_l;

			for(const auto& post : m_graph.positive[source])
			{
				Arrival arrival;
				arrival.bus = post.to;
				arrival.l = value_l * post.gain;
				arrival.r = value_r * post.gain;
				m_pending[static_cast<size_t>(frame + static_cast<int64_t>(post.delay)) % RING_SIZE].push_back(arrival);
			}
		}

		float volume = m_sequence->m_volume.readSingle(static_cast<float>(frame) * static_cast<float>(frame_scale));

		if(m_sequence->m_muted)
			volume = 0.0f;

		for(unsigned c = 0; c < channels; c++)
		{
			float out = 0.0f;

			for(unsigned b = 0; b < buses; b++)
				out += bus[static_cast<size_t>(b) * channels + c] * m_graph.output[b];

			buffer[static_cast<size_t>(i) * channels + c] = out * volume;
		}
	}
}

int BusGraphReader::getLength() const
{
	return -1;
}

int BusGraphReader::getPosition() const
{
	return static_cast<int>(m_position);
}

Specs BusGraphReader::getSpecs() const
{
	return m_sequence->getSpecs();
}

void BusGraphReader::resetState()
{
	for(auto& slot : m_pending)
		slot.clear();

	for(auto& handle : m_handles)
	{
		handle->next_local = 0;
		handle->block_begin = 0;
		handle->block_end = 0;

		if(handle->reader)
		{
			try
			{
				handle->reader->seek(0);
			}
			catch(Exception&)
			{
			}
		}
	}

	m_position = 0;
}

void BusGraphReader::seek(int position)
{
	if(position < 0)
		return;

	// A configuration change applies to the new position, not to whatever
	// was in flight; resetState() drops all posted contributions anyway.
	syncConfig();
	syncEntries();
	syncSpecs();

	resetState();

	// Replay the scene from the beginning so that state matches playing the
	// same configuration from the start. The replay is chunked by the fixed
	// work block and never stores the whole PCM; seeking is therefore O(p).
	if(position > 0)
	{
		m_scratch.assign(static_cast<size_t>(WORK_BLOCK) * m_specs_seen.channels, 0);

		int64_t left = position;

		while(left > 0)
		{
			int count = static_cast<int>(std::min<int64_t>(left, WORK_BLOCK));

			prepareBlock(m_position, count);
			renderBlock(m_position, count, m_scratch.data());

			m_position += count;
			left -= count;
		}
	}

	m_position = position;
}

void BusGraphReader::read(int& length, bool& eos, sample_t* buffer)
{
	if(length <= 0)
		return;

	syncConfig();
	syncEntries();
	syncSpecs();

	const size_t stride = m_specs_seen.channels;
	int done = 0;

	while(done < length)
	{
		int count = std::min(length - done, WORK_BLOCK);

		prepareBlock(m_position, count);
		renderBlock(m_position, count, buffer + static_cast<size_t>(done) * stride);

		m_position += count;
		done += count;
	}

	eos = false;
}

AUD_NAMESPACE_END
