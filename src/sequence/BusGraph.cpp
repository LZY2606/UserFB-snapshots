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

#include "sequence/BusGraph.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

AUD_NAMESPACE_BEGIN

namespace
{
	void fail(const char* message)
	{
		throw std::invalid_argument(message);
	}

	bool validGain(float gain)
	{
		return std::isfinite(gain) && std::fabs(gain) <= 1.0f;
	}
}

void validateBusGraph(const BusGraph& graph)
{
	if(graph.buses < 1 || graph.buses > 8)
		fail("bus graph: bus count must be in 1..8");

	if(graph.output.size() != graph.buses)
		fail("bus graph: output must hold exactly one gain per bus");

	for(float gain : graph.output)
		if(!validGain(gain))
			fail("bus graph: output gains must be finite and in [-1, 1]");

	std::set<unsigned> ids;

	for(const BusEdge& edge : graph.edges)
	{
		if(!ids.insert(edge.id).second)
			fail("bus graph: edge ids must be unique");

		if(edge.from >= graph.buses || edge.to >= graph.buses)
			fail("bus graph: edge endpoint out of range");

		if(edge.delay > 4096)
			fail("bus graph: edge delay must be in 0..4096");

		if(!validGain(edge.gain))
			fail("bus graph: edge gains must be finite and in [-1, 1]");
	}

	// The graph remaining after removing all positive delay edges must be
	// acyclic. Self loops are therefore only legal with a positive delay.
	std::vector<unsigned> indegree(graph.buses, 0);
	std::vector<std::vector<unsigned>> adjacency(graph.buses);

	for(const BusEdge& edge : graph.edges)
	{
		if(edge.delay == 0)
		{
			adjacency[edge.from].push_back(edge.to);
			indegree[edge.to]++;
		}
	}

	std::vector<unsigned> stack;

	for(unsigned bus = 0; bus < graph.buses; bus++)
		if(indegree[bus] == 0)
			stack.push_back(bus);

	unsigned visited = 0;

	while(!stack.empty())
	{
		unsigned bus = stack.back();
		stack.pop_back();
		visited++;

		for(unsigned target : adjacency[bus])
			if(--indegree[target] == 0)
				stack.push_back(target);
	}

	if(visited != graph.buses)
		fail("bus graph: zero delay edges must be acyclic");
}

void validateBusSends(const std::vector<BusSend>& sends, unsigned buses)
{
	if(buses == 0 || buses > 8)
		fail("bus sends: bus count must be in 1..8");

	std::vector<bool> seen(buses, false);

	for(const BusSend& send : sends)
	{
		if(send.bus >= buses)
			fail("bus sends: target bus does not exist");

		if(seen[send.bus])
			fail("bus sends: duplicate target bus");

		seen[send.bus] = true;

		if(!validGain(send.gain))
			fail("bus sends: gains must be finite and in [-1, 1]");
	}
}

AUD_NAMESPACE_END
