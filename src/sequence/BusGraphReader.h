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

#pragma once

/**
 * @file BusGraphReader.h
 * @ingroup sequence
 * Internal, sample accurate reader for sequence bus graphs.
 */

#include "IReader.h"
#include "sequence/BusGraph.h"
#include "sequence/AnimateableProperty.h"
#include "respec/Specification.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

AUD_NAMESPACE_BEGIN

class SequenceData;
class SequenceEntry;

/**
 * Renders a sequence sample by sample, routing entry signals through a bus
 * graph and keeping already posted positive delay contributions fixed in
 * value, target bus and arrival frame.
 */
class BusGraphReader : public IReader
{
private:
	/// A posted bus contribution waiting for its arrival frame.
	struct Arrival
	{
		unsigned bus;
		float l;
		float r;
	};

	/// The compiled, immutable-at-adoption form of a bus graph.
	struct CompiledGraph
	{
		struct Post
		{
			unsigned to;
			unsigned delay;
			float gain;
		};

		unsigned buses;
		unsigned channels;
		std::vector<float> output;
		std::vector<std::vector<std::pair<unsigned, float> > > zero;
		std::vector<std::vector<Post> > positive;
		std::vector<unsigned> topo;

		CompiledGraph();
	};

	/// Per entry reader state.
	struct Handle
	{
		std::shared_ptr<SequenceEntry> entry;
		std::shared_ptr<IReader> reader;
		std::vector<BusSend> sends;
		std::vector<sample_t> buffer;
		AnimateableProperty* volume_property;
		AnimateableProperty* panning_property;
		unsigned source_channels;
		int sound_status;
		int pos_status;
		double begin;
		double end;
		double skip;
		int64_t next_local;
		int64_t source_end;
		int64_t block_begin;
		int64_t block_end;
		bool muted;
		bool valid;

		Handle();
	};

	/// The number of output frames processed at once, bounding scratch memory.
	static const int WORK_BLOCK = 1024;

	/// The maximum positive edge delay.
	static const unsigned MAX_DELAY = 4096;

	/// The size of the arrival ring, one slot per possible offset.
	static const unsigned RING_SIZE = MAX_DELAY + 1;

	/// The sequence this reader belongs to.
	std::shared_ptr<SequenceData> m_sequence;

	/// The output position in frames.
	int64_t m_position;

	/// Last seen sequence status values.
	int m_bus_status;
	int m_entry_status;

	/// The specification last used to build readers.
	Specs m_specs_seen;

	/// The active compiled graph.
	CompiledGraph m_graph;

	/// The per entry reader states.
	std::vector<std::shared_ptr<Handle> > m_handles;

	/// Ring of posted contributions indexed by arrival frame modulo RING_SIZE.
	std::vector<std::vector<Arrival> > m_pending;

	/// Scratch output for seek replay, sized by the fixed work block.
	std::vector<sample_t> m_scratch;

	// delete copy constructor and operator=
	BusGraphReader(const BusGraphReader&) = delete;
	BusGraphReader& operator=(const BusGraphReader&) = delete;

	/**
	 * Creates a fresh reader for an entry's current sound.
	 */
	void buildReader(Handle& handle);

	/**
	 * Adopts the latest sequence bus graph if its status changed.
	 * \return Whether a new graph was adopted.
	 */
	bool syncConfig();

	/**
	 * Reconciles the entry handles with the current sequence entries and
	 * snapshots their editable state.
	 */
	void syncEntries();

	/**
	 * Rebuilds all readers if the output specification changed.
	 */
	void syncSpecs();

	/**
	 * Reads the source material needed by one work block into the handle
	 * buffers and records the active output range per handle.
	 * \param base The first output frame of the block.
	 * \param count The number of frames in the block.
	 */
	void prepareBlock(int64_t base, int count);

	/**
	 * Renders one block of output frames.
	 * \param base The first output frame of the block.
	 * \param count The number of frames to render.
	 * \param buffer The target buffer, count * output channels samples.
	 */
	void renderBlock(int64_t base, int count, sample_t* buffer);

	/**
	 * Drops all posted contributions and resets the entry readers.
	 */
	void resetState();

public:
	/**
	 * Creates a new bus graph reading sequence reader.
	 * \param sequence The sequence data.
	 * \param quality Resampling quality hint.
	 */
	BusGraphReader(std::shared_ptr<SequenceData> sequence, ResampleQuality quality = ResampleQuality::FASTEST);

	/**
	 * Destroys the reader.
	 */
	virtual ~BusGraphReader();

	virtual bool isSeekable() const;
	virtual void seek(int position);
	virtual int getLength() const;
	virtual int getPosition() const;
	virtual Specs getSpecs() const;
	virtual void read(int& length, bool& eos, sample_t* buffer);
};

AUD_NAMESPACE_END
