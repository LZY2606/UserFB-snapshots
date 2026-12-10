/******************************************************************************
 * Project:  libspatialindex - A C++ library for spatial indexing
 * Author:   Marios Hadjieleftheriou, mhadji@gmail.com
 ******************************************************************************
 * Copyright (c) 2002, Marios Hadjieleftheriou
 *
 * All rights reserved.
 * 
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
******************************************************************************/

#include <limits>

#include <spatialindex/SpatialIndex.h>
#include "RTree.h"
#include "Node.h"
#include "Leaf.h"
#include "Index.h"

using namespace SpatialIndex;
using namespace SpatialIndex::RTree;

Index::~Index()
= default;

Index::Index(SpatialIndex::RTree::RTree* pTree, id_type id, uint32_t level) : Node(pTree, id, level, pTree->m_indexCapacity)
{
}

NodePtr Index::chooseSubtree(const Region& mbr, uint32_t insertionLevel, id_stack& pathBuffer)
{
	if (m_level == insertionLevel) return NodePtr(this, &(m_pTree->m_indexPool));

	pathBuffer.push(m_identifier);

	uint32_t child = 0;

	switch (m_pTree->m_treeVariant)
	{
		case RV_LINEAR:
		case RV_QUADRATIC:
			child = findLeastEnlargement(mbr);
			break;
		case RV_RSTAR:
			if (m_level == 1)
			{
				// if this node points to leaves...
				child = findLeastOverlap(mbr);
			}
			else
			{
				child = findLeastEnlargement(mbr);
			}
		break;
		default:
			throw Tools::NotSupportedException("Index::chooseSubtree: Tree variant not supported.");
	}
	assert(child != std::numeric_limits<uint32_t>::max());

	NodePtr n = m_pTree->readNode(m_pIdentifier[child]);
	NodePtr ret = n->chooseSubtree(mbr, insertionLevel, pathBuffer);
	assert(n.unique());
	if (ret.get() == n.get()) n.relinquish();

	return ret;
}

NodePtr Index::findLeaf(const Region& mbr, id_type id, id_stack& pathBuffer)
{
	pathBuffer.push(m_identifier);

	for (uint32_t cChild = 0; cChild < m_children; ++cChild)
	{
		if (m_ptrMBR[cChild]->containsRegion(mbr))
		{
			NodePtr n = m_pTree->readNode(m_pIdentifier[cChild]);
			NodePtr l = n->findLeaf(mbr, id, pathBuffer);
			if (n.get() == l.get()) n.relinquish();
			if (l.get() != nullptr) return l;
		}
	}

	pathBuffer.pop();

	return NodePtr();
}

void Index::split(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, NodePtr& ptrLeft, NodePtr& ptrRight)
{
	++(m_pTree->m_stats.m_u64Splits);

	std::vector<uint32_t> g1, g2;

	switch (m_pTree->m_treeVariant)
	{
		case RV_LINEAR:
		case RV_QUADRATIC:
			rtreeSplit(dataLength, pData, mbr, id, g1, g2);
			break;
		case RV_RSTAR:
			rstarSplit(dataLength, pData, mbr, id, g1, g2);
			break;
		default:
			throw Tools::NotSupportedException("Index::split: Tree variant not supported.");
	}

	ptrLeft = m_pTree->m_indexPool.acquire();
	ptrRight = m_pTree->m_indexPool.acquire();

	if (ptrLeft.get() == nullptr) ptrLeft = NodePtr(new Index(m_pTree, m_identifier, m_level), &(m_pTree->m_indexPool));
	if (ptrRight.get() == nullptr) ptrRight = NodePtr(new Index(m_pTree, -1, m_level), &(m_pTree->m_indexPool));

	ptrLeft->m_nodeMBR = m_pTree->m_infiniteRegion;
	ptrRight->m_nodeMBR = m_pTree->m_infiniteRegion;

	uint32_t cIndex;

	for (cIndex = 0; cIndex < g1.size(); ++cIndex)
	{
		ptrLeft->insertEntry(0, nullptr, *(m_ptrMBR[g1[cIndex]]), m_pIdentifier[g1[cIndex]]);
	}

	for (cIndex = 0; cIndex < g2.size(); ++cIndex)
	{
		ptrRight->insertEntry(0, nullptr, *(m_ptrMBR[g2[cIndex]]), m_pIdentifier[g2[cIndex]]);
	}
}

uint32_t Index::findLeastEnlargement(const Region& r) const
{
	double area = std::numeric_limits<double>::infinity();
	uint32_t best = std::numeric_limits<uint32_t>::max();
	const uint32_t dim = m_pTree->m_dimension;
	const double* rLow = r.m_pLow;
	const double* rHigh = r.m_pHigh;

	for (uint32_t cChild = 0; cChild < m_children; ++cChild)
	{
		const double* low = m_ptrMBR[cChild]->m_pLow;
		const double* high = m_ptrMBR[cChild]->m_pHigh;

		// Compute the entry area and its area after combining with r in a
		// single pass over the bounds, without building a combined Region.
		double a = 1.0;
		double combined = 1.0;
		for (uint32_t cDim = 0; cDim < dim; ++cDim)
		{
			a *= high[cDim] - low[cDim];
			double lo = low[cDim] < rLow[cDim] ? low[cDim] : rLow[cDim];
			double hi = high[cDim] > rHigh[cDim] ? high[cDim] : rHigh[cDim];
			combined *= hi - lo;
		}
		double enl = combined - a;

		// Always accept the first child: when the areas involved have
		// overflowed to infinity, enl is NaN (inf - inf) and fails every
		// comparison below, which would otherwise return the uint32_t
		// sentinel for chooseSubtree() to index with (see #107/#303).
		if (cChild == 0 || enl < area)
		{
			area = enl;
			best = cChild;
		}
		else if (enl == area)
		{
			// this will rarely happen, so compute best area on the fly only
			// when necessary.
			if (enl == std::numeric_limits<double>::infinity()
			    || a < m_ptrMBR[best]->getArea()) best = cChild;
		}
	}

	return best;
}

uint32_t Index::findLeastOverlap(const Region& r) const
{
	const uint32_t dim = m_pTree->m_dimension;
	const uint32_t children = m_children;
	const double* rLow = r.m_pLow;
	const double* rHigh = r.m_pHigh;

	// Reuse this node's scratch; no allocation once it has reached capacity.
	m_overlapCandidates.resize(children);
	m_overlapCombinedLow.resize(children * dim);
	m_overlapCombinedHigh.resize(children * dim);
	std::vector<OverlapCandidate>& entries = m_overlapCandidates;
	std::vector<double>& combinedLow = m_overlapCombinedLow;
	std::vector<double>& combinedHigh = m_overlapCombinedHigh;

	double leastOverlap = std::numeric_limits<double>::max();
	double me = std::numeric_limits<double>::max();
	uint32_t best = 0;

	// find combined region and enlargement of every entry and store it.
	for (uint32_t cChild = 0; cChild < children; ++cChild)
	{
		const double* low = m_ptrMBR[cChild]->m_pLow;
		const double* high = m_ptrMBR[cChild]->m_pHigh;
		double* cLow = &combinedLow[cChild * dim];
		double* cHigh = &combinedHigh[cChild * dim];

		double oa = 1.0;
		double ca = 1.0;
		for (uint32_t cDim = 0; cDim < dim; ++cDim)
		{
			oa *= high[cDim] - low[cDim];
			cLow[cDim] = low[cDim] < rLow[cDim] ? low[cDim] : rLow[cDim];
			cHigh[cDim] = high[cDim] > rHigh[cDim] ? high[cDim] : rHigh[cDim];
			ca *= cHigh[cDim] - cLow[cDim];
		}

		entries[cChild].m_index = cChild;
		entries[cChild].m_enlargement = ca - oa;
		entries[cChild].m_oa = oa;
		entries[cChild].m_combinedLow = cLow;
		entries[cChild].m_combinedHigh = cHigh;

		// As in findLeastEnlargement(), always accept the first child so a
		// NaN enlargement cannot leave best unset.
		if (cChild == 0 || entries[cChild].m_enlargement < me)
		{
			me = entries[cChild].m_enlargement;
			best = cChild;
		}
		else if (entries[cChild].m_enlargement == me && entries[cChild].m_oa < entries[best].m_oa)
		{
			best = cChild;
		}
	}

	// Enlargement and area of the entry currently selected as best. These
	// track the candidate selected by the overlap-cost loop below.
	double bestEnlargement = entries[best].m_enlargement;
	double bestArea = entries[best].m_oa;

	if (me < -std::numeric_limits<double>::epsilon() || me > std::numeric_limits<double>::epsilon())
	{
		uint32_t cIterations;

		if (children > m_pTree->m_nearMinimumOverlapFactor)
		{
			// sort entries in increasing order of enlargement.
			::qsort(entries.data(), children,
							sizeof(OverlapCandidate),
							OverlapCandidate::compareEntries);
			assert(entries[0].m_enlargement <= entries[children - 1].m_enlargement);

			cIterations = m_pTree->m_nearMinimumOverlapFactor;
		}
		else
		{
			cIterations = children;
		}

		// calculate overlap of most important original entries (near minimum overlap cost).
		for (uint32_t cIndex = 0; cIndex < cIterations; ++cIndex)
		{
			double dif = 0.0;
			const OverlapCandidate& e = entries[cIndex];

			for (uint32_t cChild = 0; cChild < children; ++cChild)
			{
				if (e.m_index != cChild)
				{
					double f = Region::intersectingAreaOfBounds(
						e.m_combinedLow, e.m_combinedHigh,
						m_ptrMBR[cChild]->m_pLow, m_ptrMBR[cChild]->m_pHigh, dim);
					if (f != 0.0)
					{
						dif += f - Region::intersectingAreaOfBounds(
							m_ptrMBR[e.m_index]->m_pLow, m_ptrMBR[e.m_index]->m_pHigh,
							m_ptrMBR[cChild]->m_pLow, m_ptrMBR[cChild]->m_pHigh, dim);
					}
				}
			} // for (cChild)

			if (dif < leastOverlap)
			{
				leastOverlap = dif;
				best = e.m_index;
				bestEnlargement = e.m_enlargement;
				bestArea = e.m_oa;
			}
			else if (dif == leastOverlap)
			{
				if (e.m_enlargement == bestEnlargement)
				{
					// keep the one with least area.
					if (e.m_oa < bestArea)
					{
						best = e.m_index;
						bestEnlargement = e.m_enlargement;
						bestArea = e.m_oa;
					}
				}
				else
				{
					// keep the one with least enlargement.
					if (e.m_enlargement < bestEnlargement)
					{
						best = e.m_index;
						bestEnlargement = e.m_enlargement;
						bestArea = e.m_oa;
					}
				}
			}
		} // for (cIndex)
	}

	return best;
}

void Index::adjustTree(Node* n, id_stack& pathBuffer, bool force)
{
	++(m_pTree->m_stats.m_u64Adjustments);

	// find entry pointing to old node;
	uint32_t child;
	for (child = 0; child < m_children; ++child)
	{
		if (m_pIdentifier[child] == n->m_identifier) break;
	}

	// MBR needs recalculation if either:
	//   1. the NEW child MBR is not contained.
	//   2. the OLD child MBR is touching.
	bool bContained = m_nodeMBR.containsRegion(n->m_nodeMBR);
	bool bTouches = m_nodeMBR.touchesRegion(*(m_ptrMBR[child]));
	bool bRecompute = (! bContained || (bTouches && m_pTree->m_bTightMBRs));

	*(m_ptrMBR[child]) = n->m_nodeMBR;

	if (bRecompute || force)
	{
		recomputeNodeMBR();
	}

	m_pTree->writeNode(this);

	if ((bRecompute || force) && (! pathBuffer.empty()))
	{
		id_type cParent = pathBuffer.top(); pathBuffer.pop();
		NodePtr ptrN = m_pTree->readNode(cParent);
		Index* p = static_cast<Index*>(ptrN.get());
		p->adjustTree(this, pathBuffer, force);
	}
}

void Index::adjustTree(Node* n1, Node* n2, id_stack& pathBuffer, uint8_t* overflowTable)
{
	++(m_pTree->m_stats.m_u64Adjustments);

	// find entry pointing to old node;
	uint32_t child;
	for (child = 0; child < m_children; ++child)
	{
		if (m_pIdentifier[child] == n1->m_identifier) break;
	}

	// MBR needs recalculation if either:
	//   1. either child MBR is not contained.
	//   2. the OLD child MBR is touching.
	bool bContained1 = m_nodeMBR.containsRegion(n1->m_nodeMBR);
	bool bContained2 = m_nodeMBR.containsRegion(n2->m_nodeMBR);
	bool bContained = bContained1 && bContained2;
	bool bTouches = m_nodeMBR.touchesRegion(*(m_ptrMBR[child]));
	bool bRecompute = (! bContained || (bTouches && m_pTree->m_bTightMBRs));

	*(m_ptrMBR[child]) = n1->m_nodeMBR;

	if (bRecompute)
	{
		recomputeNodeMBR();
	}

	// No write necessary here. insertData will write the node if needed.
	//m_pTree->writeNode(this);

	bool bAdjusted = insertData(0, nullptr, n2->m_nodeMBR, n2->m_identifier, pathBuffer, overflowTable);

	// if n2 is contained in the node and there was no split or reinsert,
	// we need to adjust only if recalculation took place.
	// In all other cases insertData above took care of adjustment.
	if ((! bAdjusted) && bRecompute && (! pathBuffer.empty()))
	{
		id_type cParent = pathBuffer.top(); pathBuffer.pop();
		NodePtr ptrN = m_pTree->readNode(cParent);
		Index* p = static_cast<Index*>(ptrN.get());
		p->adjustTree(this, pathBuffer);
	}
}
