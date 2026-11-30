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
 * Headless bus graph example.
 *
 * Builds a small stereo scene, reads it through a Sequence reader and writes
 * interleaved 32 bit float PCM to the file given as the first argument. The
 * output contains the echo tails from before and after a graph change, so it
 * can be inspected with any PCM capable tool without a sound card.
 *
 * Build (from the repository root, after building audaspace):
 *   c++ -std=c++17 -Iinclude -I.task-build examples/bus_graph_example.cpp \
 *       .task-build/libaudaspace.a -lpthread -ldl -o .task-build/bus_graph_example
 *
 * Run:
 *   .task-build/bus_graph_example out.pcm
 */

#include "IReader.h"
#include "generator/Sine.h"
#include "sequence/Sequence.h"
#include "sequence/SequenceEntry.h"
#include "sequence/BusGraph.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace aud;

static BusSend send(unsigned bus, float gain)
{
	BusSend result;
	result.bus = bus;
	result.gain = gain;
	return result;
}

static BusEdge edge(unsigned id, unsigned from, unsigned to, unsigned delay, float gain)
{
	BusEdge result;
	result.id = id;
	result.from = from;
	result.to = to;
	result.delay = delay;
	result.gain = gain;
	return result;
}

int main(int argc, char** argv)
{
	if(argc != 2)
	{
		std::fprintf(stderr, "usage: %s <output.pcm>\n", argv[0]);
		return 1;
	}

	Specs specs;
	specs.rate = RATE_48000;
	specs.channels = CHANNELS_STEREO;

	Sequence sequence(specs, 24, false);

	// A short stereo tone burst.
	std::shared_ptr<Sine> tone = std::make_shared<Sine>(440.0f, RATE_48000);
	std::shared_ptr<SequenceEntry> entry = sequence.add(tone, 0.0, 0.25, 0.0);
	entry->setRelative(true);
	entry->setBusSends({send(0, 1.0f)});

	// Bus 0 feeds an echo on bus 1, which feeds back into bus 0.
	BusGraph first;
	first.buses = 2;
	first.edges = {edge(1, 0, 1, 4096, 0.5f), edge(2, 1, 0, 2400, 0.25f)};
	first.output = {1.0f, 1.0f};
	sequence.setBusGraph(first);

	// Read the first half with the first graph.
	std::shared_ptr<IReader> reader = sequence.createReader();
	const int frames = static_cast<int>(RATE_48000 * 2);
	const int change = frames / 2;
	std::vector<float> pcm(static_cast<size_t>(frames) * specs.channels, 0.0f);

	int length = change;
	bool eos = false;
	reader->read(length, eos, pcm.data());

	// Reroute between reads. The echo already posted keeps its old value,
	// target bus and arrival frame; only later input uses the new graph.
	BusGraph second;
	second.buses = 3;
	second.edges = {edge(1, 0, 2, 1200, 0.4f), edge(3, 2, 1, 0, 0.3f)};
	second.output = {1.0f, 0.5f, 1.0f};
	sequence.setBusGraph(second);

	length = frames - change;
	reader->read(length, eos, pcm.data() + static_cast<size_t>(change) * specs.channels);

	FILE* file = std::fopen(argv[1], "wb");

	if(!file)
	{
		std::fprintf(stderr, "cannot open %s\n", argv[1]);
		return 1;
	}

	std::fwrite(pcm.data(), sizeof(float), pcm.size(), file);
	std::fclose(file);

	std::printf("wrote %s: %d frames, %d channels, f32, %g Hz\n", argv[1], frames, specs.channels, specs.rate);
	return 0;
}
