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
 * @file BusGraph.h
 * @ingroup sequence
 * The bus graph used by a Sequence for shared echo return buses.
 */

#include "Audaspace.h"

#include <vector>

AUD_NAMESPACE_BEGIN

/**
 * A single edge of the bus graph.
 *
 * An edge with delay == 0 feeds the final value of bus \a from into bus \a to
 * at the same output frame. An edge with delay > 0 posts the product into
 * bus \a to at the output frame n + delay (n being the current frame).
 */
struct AUD_API BusEdge
{
	/// Unique id of this edge inside one graph.
	unsigned id;

	/// Source bus index.
	unsigned from;

	/// Target bus index.
	unsigned to;

	/// Delay in output audio frames, 0..4096.
	unsigned delay;

	/// Gain applied to the value leaving the source bus.
	float gain;
};

/**
 * A send from a sequence entry into one bus.
 */
struct AUD_API BusSend
{
	/// Target bus index.
	unsigned bus;

	/// Gain applied to the entry signal.
	float gain;
};

/**
 * A directed graph of echo buses.
 *
 * The vector \a output contains exactly one output gain per bus. Edges which
 * remain after removing all positive-delay edges must be acyclic.
 */
struct AUD_API BusGraph
{
	/// Number of buses, 1..8.
	unsigned buses;

	/// The graph edges.
	std::vector<BusEdge> edges;

	/// One output gain per bus.
	std::vector<float> output;
};

/**
 * Validates a bus graph.
 * Checks the bus count, the output gain count and values, unique edge ids,
 * edge endpoints, delays, gains and that the graph left after removing all
 * positive delay edges is acyclic.
 * \param graph The graph to validate.
 * \exception std::invalid_argument If the graph is invalid.
 */
AUD_API void validateBusGraph(const BusGraph& graph);

/**
 * Validates a send table for a given bus count.
 * Checks that targets exist, are unique and that gains are finite and in
 * [-1, 1].
 * \param sends The send table.
 * \param buses The number of existing buses.
 * \exception std::invalid_argument If the send table is invalid.
 */
AUD_API void validateBusSends(const std::vector<BusSend>& sends, unsigned buses);

AUD_NAMESPACE_END
