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

#include <cstring>
#include <cmath>
#include <limits>

#include <spatialindex/SpatialIndex.h>

#include "RTree.h"
#include "Node.h"
#include "Index.h"

using namespace SpatialIndex;
using namespace SpatialIndex::RTree;

//
// Tools::IObject interface
//
Tools::IObject* Node::clone()
{
	throw Tools::NotSupportedException("IObject::clone should never be called.");
}

//
// Tools::ISerializable interface
//
uint32_t Node::getByteArraySize()
{
	return
		(sizeof(uint32_t) +
		sizeof(uint32_t) +
		sizeof(uint32_t) +
		(m_children * (m_pTree->m_dimension * sizeof(double) * 2 + sizeof(id_type) + sizeof(uint32_t))) +
		m_totalDataLength +
		(2 * m_pTree->m_dimension * sizeof(double)));
}

void Node::loadFromByteArray(const uint8_t* ptr)
{
	m_children = 0;
	m_totalDataLength = 0;

	// skip the node type information, it is not needed.
	ptr += sizeof(uint32_t);

	memcpy(&m_level, ptr, sizeof(uint32_t));
	ptr += sizeof(uint32_t);

	uint32_t childCount;
	memcpy(&childCount, ptr, sizeof(uint32_t));
	ptr += sizeof(uint32_t);

	for (uint32_t u32Child = 0; u32Child < childCount; ++u32Child)
	{
		RegionPtr& slot = m_ptrMBR[u32Child];
		if (slot.get() == nullptr || slot->m_dimension != m_pTree->m_dimension)
		{
			// Fresh node (or a larger tree): take a Region from the pool.
			slot = acquireRegion();
		}
		// Recycled pooled nodes keep their child Regions, which we overwrite
		// below instead of returning them to the pool and re-acquiring.

		memcpy(slot->m_pLow, ptr, m_pTree->m_dimension * sizeof(double));
		ptr += m_pTree->m_dimension * sizeof(double);
		memcpy(slot->m_pHigh, ptr, m_pTree->m_dimension * sizeof(double));
		ptr += m_pTree->m_dimension * sizeof(double);
		memcpy(&(m_pIdentifier[u32Child]), ptr, sizeof(id_type));
		ptr += sizeof(id_type);

		memcpy(&(m_pDataLength[u32Child]), ptr, sizeof(uint32_t));
		ptr += sizeof(uint32_t);

		if (m_pDataLength[u32Child] > 0)
		{
			m_totalDataLength += m_pDataLength[u32Child];
			m_pData[u32Child] = new uint8_t[m_pDataLength[u32Child]];
			memcpy(m_pData[u32Child], ptr, m_pDataLength[u32Child]);
			ptr += m_pDataLength[u32Child];
		}
		else
		{
			m_pData[u32Child] = nullptr;
		}

		//m_nodeMBR.combineRegion(*(m_ptrMBR[u32Child]));
	}

	m_children = childCount;

	// This overwrites every bound of m_nodeMBR, so no prior reset is needed.
	memcpy(m_nodeMBR.m_pLow, ptr, m_pTree->m_dimension * sizeof(double));
	ptr += m_pTree->m_dimension * sizeof(double);
	memcpy(m_nodeMBR.m_pHigh, ptr, m_pTree->m_dimension * sizeof(double));
	//ptr += m_pTree->m_dimension * sizeof(double);
}

void Node::storeToByteArray(uint8_t** data, uint32_t& len)
{
	len = getByteArraySize();

	*data = new uint8_t[len];
	uint8_t* end = storeBody(*data);

	assert(len == (end - *data) + m_pTree->m_dimension * sizeof(double));
}

uint8_t* Node::storeToReusableBuffer(uint32_t& len)
{
	len = getByteArraySize();
	m_serialized.resize(len);
	uint8_t* end = storeBody(m_serialized.data());
	assert(len == (end - m_serialized.data()) + m_pTree->m_dimension * sizeof(double));
	return m_serialized.data();
}

uint8_t* Node::storeBody(uint8_t* ptr) const
{
	uint32_t nodeType;

	if (m_level == 0) nodeType = PersistentLeaf;
	else nodeType = PersistentIndex;

	memcpy(ptr, &nodeType, sizeof(uint32_t));
	ptr += sizeof(uint32_t);

	memcpy(ptr, &m_level, sizeof(uint32_t));
	ptr += sizeof(uint32_t);

	memcpy(ptr, &m_children, sizeof(uint32_t));
	ptr += sizeof(uint32_t);

	for (uint32_t u32Child = 0; u32Child < m_children; ++u32Child)
	{
		memcpy(ptr, m_ptrMBR[u32Child]->m_pLow, m_pTree->m_dimension * sizeof(double));
		ptr += m_pTree->m_dimension * sizeof(double);
		memcpy(ptr, m_ptrMBR[u32Child]->m_pHigh, m_pTree->m_dimension * sizeof(double));
		ptr += m_pTree->m_dimension * sizeof(double);
		memcpy(ptr, &(m_pIdentifier[u32Child]), sizeof(id_type));
		ptr += sizeof(id_type);

		memcpy(ptr, &(m_pDataLength[u32Child]), sizeof(uint32_t));
		ptr += sizeof(uint32_t);

		if (m_pDataLength[u32Child] > 0)
		{
			memcpy(ptr, m_pData[u32Child], m_pDataLength[u32Child]);
			ptr += m_pDataLength[u32Child];
		}
	}

	// store the node MBR for efficiency. This increases the node size a little bit.
	memcpy(ptr, m_nodeMBR.m_pLow, m_pTree->m_dimension * sizeof(double));
	ptr += m_pTree->m_dimension * sizeof(double);
	memcpy(ptr, m_nodeMBR.m_pHigh, m_pTree->m_dimension * sizeof(double));
	//ptr += m_pTree->m_dimension * sizeof(double);

	return ptr;
}

//
// SpatialIndex::IEntry interface
//
SpatialIndex::id_type Node::getIdentifier() const
{
	return m_identifier;
}

void Node::getShape(IShape** out) const
{
	*out = new Region(m_nodeMBR);
}

//
// SpatialIndex::INode interface
//
uint32_t Node::getChildrenCount() const
{
	return m_children;
}

SpatialIndex::id_type Node::getChildIdentifier(uint32_t index) const
{
	if (index >= m_children) throw Tools::IndexOutOfBoundsException(index);

	return m_pIdentifier[index];
}

void Node::getChildShape(uint32_t index, IShape** out) const
{
	if (index >= m_children) throw Tools::IndexOutOfBoundsException(index);

	*out = new Region(*(m_ptrMBR[index]));
}

void Node::getChildData(uint32_t index, uint32_t& length, uint8_t** data) const
{
	if (index >= m_children) throw Tools::IndexOutOfBoundsException(index);
	if (m_pData[index] == nullptr)
	{
		length = 0;
		data = nullptr;
	}
	else
	{
		length = m_pDataLength[index];
		*data = m_pData[index];
	}
}

uint32_t Node::getLevel() const
{
	return m_level;
}

bool Node::isLeaf() const
{
	return (m_level == 0);
}

bool Node::isIndex() const
{
	return (m_level != 0);
}

//
// Internal
//

Node::Node()
= default;

Node::Node(SpatialIndex::RTree::RTree* pTree, id_type id, uint32_t level, uint32_t capacity) :
	m_pTree(pTree),
	m_level(level),
	m_identifier(id),
	m_children(0),
	m_capacity(capacity),
	m_pData(nullptr),
	m_ptrMBR(nullptr),
	m_pIdentifier(nullptr),
	m_pDataLength(nullptr),
	m_totalDataLength(0)
{
	m_nodeMBR.makeInfinite(m_pTree->m_dimension);

	try
	{
		m_pDataLength = new uint32_t[m_capacity + 1];
		m_pData = new uint8_t*[m_capacity + 1];
		m_ptrMBR = new RegionPtr[m_capacity + 1];
		m_pIdentifier = new id_type[m_capacity + 1];
	}
	catch (...)
	{
		delete[] m_pDataLength;
		delete[] m_pData;
		delete[] m_ptrMBR;
		delete[] m_pIdentifier;
		throw;
	}
}

Node::~Node()
{
	if (m_pData != nullptr)
	{
		for (uint32_t u32Child = 0; u32Child < m_children; ++u32Child)
		{
			if (m_pData[u32Child] != nullptr) delete[] m_pData[u32Child];
		}

		delete[] m_pData;
	}

	delete[] m_pDataLength;
	delete[] m_ptrMBR;
	delete[] m_pIdentifier;
}

Node& Node::operator=(const Node&)
{
	throw Tools::IllegalStateException("operator =: This should never be called.");
}

RegionPtr Node::acquireRegion()
{
	RegionPtr r = m_pTree->m_regionPool.acquire();
	if (r->m_dimension != m_pTree->m_dimension) *r = m_pTree->m_infiniteRegion;
	return r;
}

RegionPtr Node::acquireRegionCopy(const Region& src)
{
	RegionPtr r = acquireRegion();
	memcpy(r->m_pLow, src.m_pLow, m_pTree->m_dimension * sizeof(double));
	memcpy(r->m_pHigh, src.m_pHigh, m_pTree->m_dimension * sizeof(double));
	return r;
}

void Node::setChildRegion(uint32_t s, const Region& src)
{
	RegionPtr& slot = m_ptrMBR[s];
	if (slot.get() == nullptr || slot->m_dimension != m_pTree->m_dimension)
	{
		slot = acquireRegionCopy(src);
	}
	else
	{
		memcpy(slot->m_pLow, src.m_pLow, m_pTree->m_dimension * sizeof(double));
		memcpy(slot->m_pHigh, src.m_pHigh, m_pTree->m_dimension * sizeof(double));
	}
}

void Node::recomputeNodeMBR()
{
	const uint32_t dim = m_nodeMBR.m_dimension;

	for (uint32_t cDim = 0; cDim < dim; ++cDim)
	{
		m_nodeMBR.m_pLow[cDim] = std::numeric_limits<double>::max();
		m_nodeMBR.m_pHigh[cDim] = -std::numeric_limits<double>::max();
	}

	// Single pass over the children; each bound is the same min/max sequence
	// as the dimension-outer loop, just traversed in a cache-friendly order.
	for (uint32_t cChild = 0; cChild < m_children; ++cChild)
	{
		const double* low = m_ptrMBR[cChild]->m_pLow;
		const double* high = m_ptrMBR[cChild]->m_pHigh;
		for (uint32_t cDim = 0; cDim < dim; ++cDim)
		{
			m_nodeMBR.m_pLow[cDim] = std::min(m_nodeMBR.m_pLow[cDim], low[cDim]);
			m_nodeMBR.m_pHigh[cDim] = std::max(m_nodeMBR.m_pHigh[cDim], high[cDim]);
		}
	}
}

void Node::insertEntry(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id)
{
	assert(m_children < m_capacity);

	m_pDataLength[m_children] = dataLength;
	m_pData[m_children] = pData;
	// The slot may already hold a Region from a previous, larger occupancy of
	// this pooled node; setChildRegion overwrites it instead of cycling the pool.
	setChildRegion(m_children, mbr);
	m_pIdentifier[m_children] = id;

	m_totalDataLength += dataLength;
	++m_children;

	m_nodeMBR.combineRegion(mbr);
}

void Node::deleteEntry(uint32_t index)
{
	assert(index >= 0 && index < m_children);

	// cache it, since I might need it for "touches" later.
	RegionPtr ptrR = m_ptrMBR[index];

	m_totalDataLength -= m_pDataLength[index];
	if (m_pData[index] != nullptr) delete[] m_pData[index];

	if (m_children > 1 && index != m_children - 1)
	{
		m_pDataLength[index] = m_pDataLength[m_children - 1];
		m_pData[index] = m_pData[m_children - 1];
		m_ptrMBR[index] = m_ptrMBR[m_children - 1];
		m_pIdentifier[index] = m_pIdentifier[m_children - 1];
	}

	--m_children;

	// WARNING: index has now changed. Do not use it below here.

	if (m_children == 0)
	{
		m_nodeMBR = m_pTree->m_infiniteRegion;
	}
	else if (m_pTree->m_bTightMBRs && m_nodeMBR.touchesRegion(*ptrR))
	{
		for (uint32_t cDim = 0; cDim < m_nodeMBR.m_dimension; ++cDim)
		{
			m_nodeMBR.m_pLow[cDim] = std::numeric_limits<double>::max();
			m_nodeMBR.m_pHigh[cDim] = -std::numeric_limits<double>::max();

			for (uint32_t u32Child = 0; u32Child < m_children; ++u32Child)
			{
				m_nodeMBR.m_pLow[cDim] = std::min(m_nodeMBR.m_pLow[cDim], m_ptrMBR[u32Child]->m_pLow[cDim]);
				m_nodeMBR.m_pHigh[cDim] = std::max(m_nodeMBR.m_pHigh[cDim], m_ptrMBR[u32Child]->m_pHigh[cDim]);
			}
		}
	}
}

bool Node::insertData(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, id_stack& pathBuffer, uint8_t* overflowTable)
{
	if (m_children < m_capacity)
	{
		bool adjusted = false;

		// this has to happen before insertEntry modifies m_nodeMBR.
		bool b = m_nodeMBR.containsRegion(mbr);

		insertEntry(dataLength, pData, mbr, id);
		m_pTree->writeNode(this);

		if ((! b) && (! pathBuffer.empty()))
		{
			id_type cParent = pathBuffer.top(); pathBuffer.pop();
			NodePtr ptrN = m_pTree->readNode(cParent);
			Index* p = static_cast<Index*>(ptrN.get());
			p->adjustTree(this, pathBuffer);
			adjusted = true;
		}

		return adjusted;
	}
	else if (m_pTree->m_treeVariant == RV_RSTAR && (! pathBuffer.empty()) && overflowTable[m_level] == 0)
	{
		overflowTable[m_level] = 1;

		std::vector<uint32_t> vReinsert, vKeep;
		reinsertData(dataLength, pData, mbr, id, vReinsert, vKeep);

		uint32_t lReinsert = static_cast<uint32_t>(vReinsert.size());
		uint32_t lKeep = static_cast<uint32_t>(vKeep.size());

		// Reuse this node's scratch storage instead of eight per-overflow
		// heap arrays. RegionPtr copies keep the removed entry regions alive
		// while they are re-inserted below.
		m_reinsertData.resize(lReinsert);
		m_reinsertMBR.resize(lReinsert);
		m_reinsertId.resize(lReinsert);
		m_reinsertLen.resize(lReinsert);
		m_keepData.resize(m_capacity + 1);
		m_keepMBR.resize(m_capacity + 1);
		m_keepId.resize(m_capacity + 1);
		m_keepLen.resize(m_capacity + 1);

		uint32_t cIndex;

		for (cIndex = 0; cIndex < lReinsert; ++cIndex)
		{
			m_reinsertLen[cIndex] = m_pDataLength[vReinsert[cIndex]];
			m_reinsertData[cIndex] = m_pData[vReinsert[cIndex]];
			m_reinsertMBR[cIndex] = m_ptrMBR[vReinsert[cIndex]];
			m_reinsertId[cIndex] = m_pIdentifier[vReinsert[cIndex]];
		}

		for (cIndex = 0; cIndex < lKeep; ++cIndex)
		{
			m_keepLen[cIndex] = m_pDataLength[vKeep[cIndex]];
			m_keepData[cIndex] = m_pData[vKeep[cIndex]];
			m_keepMBR[cIndex] = m_ptrMBR[vKeep[cIndex]];
			m_keepId[cIndex] = m_pIdentifier[vKeep[cIndex]];
		}

		// Compact the kept entries back into this node's own capacity-sized
		// arrays; no allocation, and the entry data ownership is unchanged.
		for (cIndex = 0; cIndex < lKeep; ++cIndex)
		{
			m_pDataLength[cIndex] = m_keepLen[cIndex];
			m_pData[cIndex] = m_keepData[cIndex];
			m_ptrMBR[cIndex] = m_keepMBR[cIndex];
			m_pIdentifier[cIndex] = m_keepId[cIndex];
		}
		// Detach the remaining (removed) slot regions so they are owned solely
		// by the reinsert scratch until they go back into the tree.
		for (cIndex = lKeep; cIndex <= m_capacity; ++cIndex)
		{
			m_ptrMBR[cIndex] = RegionPtr();
			m_pData[cIndex] = nullptr;
			m_pDataLength[cIndex] = 0;
		}

		m_children = lKeep;
		m_totalDataLength = 0;
		for (uint32_t u32Child = 0; u32Child < m_children; ++u32Child) m_totalDataLength += m_pDataLength[u32Child];

		recomputeNodeMBR();

		m_pTree->writeNode(this);

		// Diversion from R*-Tree algorithm here. First adjust
		// the path to the root, then start reinserts, to avoid complicated handling
		// of changes to the same node from multiple insertions.
		id_type cParent = pathBuffer.top(); pathBuffer.pop();
		NodePtr ptrN = m_pTree->readNode(cParent);
		Index* p = static_cast<Index*>(ptrN.get());
		p->adjustTree(this, pathBuffer, true);

		for (cIndex = 0; cIndex < lReinsert; ++cIndex)
		{
			m_pTree->insertData_impl(
				m_reinsertLen[cIndex], m_reinsertData[cIndex],
				*(m_reinsertMBR[cIndex]), m_reinsertId[cIndex],
				m_level, overflowTable);
			// The entry's data/region ownership has been taken by the tree.
			m_reinsertData[cIndex] = nullptr;
			m_reinsertMBR[cIndex] = RegionPtr();
		}

		return true;
	}
	else
	{
		NodePtr n;
		NodePtr nn;
		split(dataLength, pData, mbr, id, n, nn);

		if (pathBuffer.empty())
		{
			n->m_level = m_level;
			nn->m_level = m_level;
			n->m_identifier = -1;
			nn->m_identifier = -1;
			m_pTree->writeNode(n.get());
			m_pTree->writeNode(nn.get());

			NodePtr ptrR = m_pTree->m_indexPool.acquire();
			if (ptrR.get() == nullptr)
			{
				ptrR = NodePtr(new Index(m_pTree, m_pTree->m_rootID, m_level + 1), &(m_pTree->m_indexPool));
			}
			else
			{
				//ptrR->m_pTree = m_pTree;
				ptrR->m_identifier = m_pTree->m_rootID;
				ptrR->m_level = m_level + 1;
				ptrR->m_nodeMBR = m_pTree->m_infiniteRegion;
			}

			ptrR->insertEntry(0, nullptr, n->m_nodeMBR, n->m_identifier);
			ptrR->insertEntry(0, nullptr, nn->m_nodeMBR, nn->m_identifier);

			m_pTree->writeNode(ptrR.get());

			m_pTree->m_stats.m_nodesInLevel[m_level] = 2;
			m_pTree->m_stats.m_nodesInLevel.push_back(1);
			m_pTree->m_stats.m_u32TreeHeight = m_level + 2;
		}
		else
		{
			n->m_level = m_level;
			nn->m_level = m_level;
			n->m_identifier = m_identifier;
			nn->m_identifier = -1;

			m_pTree->writeNode(n.get());
			m_pTree->writeNode(nn.get());

			id_type cParent = pathBuffer.top(); pathBuffer.pop();
			NodePtr ptrN = m_pTree->readNode(cParent);
			Index* p = static_cast<Index*>(ptrN.get());
			p->adjustTree(n.get(), nn.get(), pathBuffer, overflowTable);
		}

		return true;
	}
}

void Node::reinsertData(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, std::vector<uint32_t>& reinsert, std::vector<uint32_t>& keep)
{
	const uint32_t dim = m_nodeMBR.m_dimension;
	const uint32_t entryCount = m_capacity + 1;

	m_pDataLength[m_children] = dataLength;
	m_pData[m_children] = pData;
	setChildRegion(m_children, mbr);
	m_pIdentifier[m_children] = id;

	// Reuse this pooled node's scratch buffers.
	m_scratchReinsert.resize(entryCount);
	std::vector<ReinsertItem>& v = m_scratchReinsert;
	m_scratchCenter.resize(dim);
	std::vector<double>& nodeCenter = m_scratchCenter;

	// Center of the node MBR, computed once per dimension (Point-free version
	// of the original m_nodeMBR.getCenter()).
	for (uint32_t cDim = 0; cDim < dim; ++cDim)
		nodeCenter[cDim] = (m_nodeMBR.m_pLow[cDim] + m_nodeMBR.m_pHigh[cDim]) / 2.0;

	for (uint32_t u32Child = 0; u32Child < entryCount; ++u32Child)
	{
		v[u32Child].m_index = u32Child;
		v[u32Child].m_dist = 0.0;

		// calculate relative distance of every entry from the node MBR (ignore square root.)
		for (uint32_t cDim = 0; cDim < dim; ++cDim)
		{
			double entryCenter = (m_ptrMBR[u32Child]->m_pLow[cDim] + m_ptrMBR[u32Child]->m_pHigh[cDim]) / 2.0;
			double d = nodeCenter[cDim] - entryCenter;
			v[u32Child].m_dist += d * d;
		}
	}

	// sort by increasing order of distances.
	::qsort(v.data(), entryCount, sizeof(ReinsertItem), ReinsertItem::compare);

	uint32_t cReinsert = static_cast<uint32_t>(std::floor(entryCount * m_pTree->m_reinsertFactor));

	for (uint32_t cCount = 0; cCount < entryCount; ++cCount)
	{
		if (cCount < entryCount - cReinsert)
		{
			// Keep all but cReinsert nodes
			keep.push_back(v[cCount].m_index);
		}
		else
		{
			// Remove cReinsert nodes which will be
			// reinserted into the tree. Since our array
			// is already sorted in ascending order this
			// matches the order suggested in the paper.
			reinsert.push_back(v[cCount].m_index);
		}
	}
}

void Node::rtreeSplit(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, std::vector<uint32_t>& group1, std::vector<uint32_t>& group2)
{
	uint32_t u32Child;
	uint32_t minimumLoad = static_cast<uint32_t>(std::floor(m_capacity * m_pTree->m_fillFactor));

	// use this mask array for marking visited entries.
	uint8_t* mask = new uint8_t[m_capacity + 1];
	memset(mask, 0, m_capacity + 1);

	// insert new data in the node for easier manipulation. Data arrays are always
	// by one larger than node capacity.
	m_pDataLength[m_capacity] = dataLength;
	m_pData[m_capacity] = pData;
	setChildRegion(m_capacity, mbr);
	m_pIdentifier[m_capacity] = id;
	// m_totalDataLength does not need to be increased here.

	// initialize each group with the seed entries.
	uint32_t seed1, seed2;
	pickSeeds(seed1, seed2);

	group1.push_back(seed1);
	group2.push_back(seed2);

	mask[seed1] = 1;
	mask[seed2] = 1;

	// find MBR of each group.
	RegionPtr mbr1 = m_pTree->m_regionPool.acquire();
	*mbr1 = *(m_ptrMBR[seed1]);
	RegionPtr mbr2 = m_pTree->m_regionPool.acquire();
	*mbr2 = *(m_ptrMBR[seed2]);

	// count how many entries are left unchecked (exclude the seeds here.)
	uint32_t cRemaining = m_capacity + 1 - 2;

	while (cRemaining > 0)
	{
		if (minimumLoad - group1.size() == cRemaining)
		{
			// all remaining entries must be assigned to group1 to comply with minimum load requirement.
			for (u32Child = 0; u32Child < m_capacity + 1; ++u32Child)
			{
				if (mask[u32Child] == 0)
				{
					group1.push_back(u32Child);
					mask[u32Child] = 1;
					--cRemaining;
				}
			}
		}
		else if (minimumLoad - group2.size() == cRemaining)
		{
			// all remaining entries must be assigned to group2 to comply with minimum load requirement.
			for (u32Child = 0; u32Child < m_capacity + 1; ++u32Child)
			{
				if (mask[u32Child] == 0)
				{
					group2.push_back(u32Child);
					mask[u32Child] = 1;
					--cRemaining;
				}
			}
		}
		else
		{
			// For all remaining entries compute the difference of the cost of grouping an
			// entry in either group. When done, choose the entry that yielded the maximum
			// difference. In case of linear split, select any entry (e.g. the first one.)
			uint32_t sel = std::numeric_limits<uint32_t>::max();
			double md1 = 0.0, md2 = 0.0;
			double m = -std::numeric_limits<double>::max();
			double d1, d2, d;
			double a1 = mbr1->getArea();
			double a2 = mbr2->getArea();

			RegionPtr a = m_pTree->m_regionPool.acquire();
			RegionPtr b = m_pTree->m_regionPool.acquire();

			for (u32Child = 0; u32Child < m_capacity + 1; ++u32Child)
			{
				if (mask[u32Child] == 0)
				{
					mbr1->getCombinedRegion(*a, *(m_ptrMBR[u32Child]));
					d1 = a->getArea() - a1;
					mbr2->getCombinedRegion(*b, *(m_ptrMBR[u32Child]));
					d2 = b->getArea() - a2;
					d = std::abs(d1 - d2);

					// Always accept the first remaining entry: d is NaN when
					// the areas involved have overflowed to infinity, and NaN
					// fails every comparison, which would otherwise leave sel
					// uninitialized and used as an index (see #107/#303).
					if (sel == std::numeric_limits<uint32_t>::max() || d > m)
					{
						m = d;
						md1 = d1; md2 = d2;
						sel = u32Child;
						if (m_pTree->m_treeVariant== RV_LINEAR || m_pTree->m_treeVariant == RV_RSTAR) break;
					}
				}
			}

			// determine the group where we should add the new entry.
			int32_t group = -1;

			if (md1 < md2)
			{
				group1.push_back(sel);
				group = 1;
			}
			else if (md2 < md1)
			{
				group2.push_back(sel);
				group = 2;
			}
			else if (a1 < a2)
			{
				group1.push_back(sel);
				group = 1;
			}
			else if (a2 < a1)
			{
				group2.push_back(sel);
				group = 2;
			}
			else if (group1.size() < group2.size())
			{
				group1.push_back(sel);
				group = 1;
			}
			else if (group2.size() < group1.size())
			{
				group2.push_back(sel);
				group = 2;
			}
			else
			{
				group1.push_back(sel);
				group = 1;
			}
			mask[sel] = 1;
			--cRemaining;
			if (group == 1)
			{
				mbr1->combineRegion(*(m_ptrMBR[sel]));
			}
			else
			{
				mbr2->combineRegion(*(m_ptrMBR[sel]));
			}
		}
	}

	delete[] mask;
}

void Node::rstarSplit(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, std::vector<uint32_t>& group1, std::vector<uint32_t>& group2)
{
	const uint32_t dim = m_pTree->m_dimension;
	const uint32_t N = m_capacity + 1;

	m_pDataLength[m_capacity] = dataLength;
	m_pData[m_capacity] = pData;
	setChildRegion(m_capacity, mbr);
	m_pIdentifier[m_capacity] = id;
	// m_totalDataLength does not need to be increased here.

	uint32_t nodeSPF = static_cast<uint32_t>(
		std::floor(N * m_pTree->m_splitDistributionFactor));
	uint32_t splitDistribution = N - (2 * nodeSPF) + 2;

	// Reuse this pooled node's scratch buffers; only grow (never shrink) them.
	m_scratchLow.resize(N);
	m_scratchHigh.resize(N);
	std::vector<SplitItem>& dataLow = m_scratchLow;
	std::vector<SplitItem>& dataHigh = m_scratchHigh;
	for (uint32_t u32Child = 0; u32Child < N; ++u32Child)
	{
		dataLow[u32Child] = SplitItem{m_ptrMBR[u32Child].get(), u32Child, 0};
		dataHigh[u32Child] = dataLow[u32Child];
	}

	// Reusable prefix/suffix combined-bound work arrays for one ordering.
	// Prefix i is the combination of items 0..i and suffix i of items i..N-1;
	// min/max are exact, so every split distribution gets the same bounds the
	// per-distribution combineRegion loops computed, but in O(N*dim) total.
	m_scratchPreLow.resize(N * dim);
	m_scratchPreHigh.resize(N * dim);
	m_scratchSufLow.resize(N * dim);
	m_scratchSufHigh.resize(N * dim);
	std::vector<double>& preLow = m_scratchPreLow;
	std::vector<double>& preHigh = m_scratchPreHigh;
	std::vector<double>& sufLow = m_scratchSufLow;
	std::vector<double>& sufHigh = m_scratchSufHigh;

	auto buildBounds = [&](const std::vector<SplitItem>& order)
	{
		for (uint32_t cDim = 0; cDim < dim; ++cDim)
		{
			preLow[cDim] = order[0].m_pRegion->m_pLow[cDim];
			preHigh[cDim] = order[0].m_pRegion->m_pHigh[cDim];
		}
		for (uint32_t i = 1; i < N; ++i)
		{
			const double* lo = order[i].m_pRegion->m_pLow;
			const double* hi = order[i].m_pRegion->m_pHigh;
			for (uint32_t cDim = 0; cDim < dim; ++cDim)
			{
				preLow[i * dim + cDim] = std::min(preLow[(i - 1) * dim + cDim], lo[cDim]);
				preHigh[i * dim + cDim] = std::max(preHigh[(i - 1) * dim + cDim], hi[cDim]);
			}
		}
		for (uint32_t cDim = 0; cDim < dim; ++cDim)
		{
			sufLow[(N - 1) * dim + cDim] = order[N - 1].m_pRegion->m_pLow[cDim];
			sufHigh[(N - 1) * dim + cDim] = order[N - 1].m_pRegion->m_pHigh[cDim];
		}
		for (uint32_t i = N - 1; i > 0; --i)
		{
			const double* lo = order[i - 1].m_pRegion->m_pLow;
			const double* hi = order[i - 1].m_pRegion->m_pHigh;
			for (uint32_t cDim = 0; cDim < dim; ++cDim)
			{
				sufLow[(i - 1) * dim + cDim] = std::min(sufLow[i * dim + cDim], lo[cDim]);
				sufHigh[(i - 1) * dim + cDim] = std::max(sufHigh[i * dim + cDim], hi[cDim]);
			}
		}
	};

	double minimumMargin = std::numeric_limits<double>::max();
	uint32_t splitAxis = std::numeric_limits<uint32_t>::max();
	uint32_t sortOrder = std::numeric_limits<uint32_t>::max();

	// chooseSplitAxis.
	for (uint32_t cDim = 0; cDim < dim; ++cDim)
	{
		// Both orderings sort on this axis; keep sortDim in sync because the
		// value items are independent copies (the original shared one object).
		for (uint32_t u32Child = 0; u32Child < N; ++u32Child)
		{
			dataLow[u32Child].m_sortDim = cDim;
			dataHigh[u32Child].m_sortDim = cDim;
		}

		::qsort(dataLow.data(), N, sizeof(SplitItem), SplitItem::compareLow);
		::qsort(dataHigh.data(), N, sizeof(SplitItem), SplitItem::compareHigh);

		// calculate sum of margins for all distributions.
		double marginl = 0.0;
		double marginh = 0.0;

		buildBounds(dataLow);
		for (uint32_t u32Child = 1; u32Child <= splitDistribution; ++u32Child)
		{
			uint32_t l = nodeSPF - 1 + u32Child;
			marginl += Region::marginOfBounds(&preLow[(l - 1) * dim], &preHigh[(l - 1) * dim], dim)
				+ Region::marginOfBounds(&sufLow[l * dim], &sufHigh[l * dim], dim);
		}

		buildBounds(dataHigh);
		for (uint32_t u32Child = 1; u32Child <= splitDistribution; ++u32Child)
		{
			uint32_t l = nodeSPF - 1 + u32Child;
			marginh += Region::marginOfBounds(&preLow[(l - 1) * dim], &preHigh[(l - 1) * dim], dim)
				+ Region::marginOfBounds(&sufLow[l * dim], &sufHigh[l * dim], dim);
		}

		double margin = std::min(marginl, marginh);

		// Keep minimum margin as split axis. Combining otherwise-finite
		// child MBRs can still overflow marginl/marginh to infinity; the
		// first dimension is always accepted so splitAxis/sortOrder never
		// stay at their sentinel values in that case (see #107/#303).
		if (cDim == 0 || margin < minimumMargin)
		{
			minimumMargin = margin;
			splitAxis = cDim;
			sortOrder = (marginl < marginh) ? 0 : 1;
		}

		// increase the dimension according to which the data entries should be sorted.
		for (uint32_t u32Child = 0; u32Child < N; ++u32Child)
		{
			dataLow[u32Child].m_sortDim = cDim + 1;
		}
	} // for (cDim)

	for (uint32_t u32Child = 0; u32Child < N; ++u32Child)
	{
		dataLow[u32Child].m_sortDim = splitAxis;
	}

	::qsort(dataLow.data(), N, sizeof(SplitItem), (sortOrder == 0) ? SplitItem::compareLow : SplitItem::compareHigh);
	buildBounds(dataLow);

	double ma = std::numeric_limits<double>::max();
	double mo = std::numeric_limits<double>::max();
	uint32_t splitPoint = std::numeric_limits<uint32_t>::max();

	for (uint32_t u32Child = 1; u32Child <= splitDistribution; ++u32Child)
	{
		uint32_t l = nodeSPF - 1 + u32Child;

		const double* bb1Low = &preLow[(l - 1) * dim];
		const double* bb1High = &preHigh[(l - 1) * dim];
		const double* bb2Low = &sufLow[l * dim];
		const double* bb2High = &sufHigh[l * dim];

		double o = Region::intersectingAreaOfBounds(bb1Low, bb1High, bb2Low, bb2High, dim);

		// As above, overlap/area can overflow to infinity for otherwise
		// finite input; always accept the first distribution so splitPoint
		// never stays at its sentinel value.
		if (u32Child == 1 || o < mo)
		{
			splitPoint = u32Child;
			mo = o;
			ma = Region::areaOfBounds(bb1Low, bb1High, dim) + Region::areaOfBounds(bb2Low, bb2High, dim);
		}
		else if (o == mo)
		{
			double a = Region::areaOfBounds(bb1Low, bb1High, dim) + Region::areaOfBounds(bb2Low, bb2High, dim);

			if (a < ma)
			{
				splitPoint = u32Child;
				ma = a;
			}
		}
	} // for (u32Child)

	uint32_t l1 = nodeSPF - 1 + splitPoint;

	for (uint32_t cIndex = 0; cIndex < l1; ++cIndex)
	{
		group1.push_back(dataLow[cIndex].m_index);
	}

	for (uint32_t cIndex = l1; cIndex <= m_capacity; ++cIndex)
	{
		group2.push_back(dataLow[cIndex].m_index);
	}
}

void Node::pickSeeds(uint32_t& index1, uint32_t& index2)
{
	double separation = -std::numeric_limits<double>::max();
	double inefficiency = -std::numeric_limits<double>::max();
	uint32_t cDim, u32Child, cIndex;

	// Seed with the first two entries. Every selection below is guarded by a
	// comparison that NaN fails, and NaN is reachable from finite input once
	// an area/width overflows to infinity; without these defaults the caller
	// would split on two uninitialized indices (see #107/#303).
	index1 = 0;
	index2 = 1;

	switch (m_pTree->m_treeVariant)
	{
		case RV_LINEAR:
		case RV_RSTAR:
			for (cDim = 0; cDim < m_pTree->m_dimension; ++cDim)
			{
				double leastLower = m_ptrMBR[0]->m_pLow[cDim];
				double greatestUpper = m_ptrMBR[0]->m_pHigh[cDim];
				uint32_t greatestLower = 0;
				uint32_t leastUpper = 0;
				double width;

				for (u32Child = 1; u32Child <= m_capacity; ++u32Child)
				{
					if (m_ptrMBR[u32Child]->m_pLow[cDim] > m_ptrMBR[greatestLower]->m_pLow[cDim]) greatestLower = u32Child;
					if (m_ptrMBR[u32Child]->m_pHigh[cDim] < m_ptrMBR[leastUpper]->m_pHigh[cDim]) leastUpper = u32Child;

					leastLower = std::min(m_ptrMBR[u32Child]->m_pLow[cDim], leastLower);
					greatestUpper = std::max(m_ptrMBR[u32Child]->m_pHigh[cDim], greatestUpper);
				}

				width = greatestUpper - leastLower;
				if (width <= 0) width = 1;

				double f = (m_ptrMBR[greatestLower]->m_pLow[cDim] - m_ptrMBR[leastUpper]->m_pHigh[cDim]) / width;

				if (f > separation)
				{
					index1 = leastUpper;
					index2 = greatestLower;
					separation = f;
				}
			}  // for (cDim)

			if (index1 == index2)
			{
				if (index2 == 0) ++index2;
				else --index2;
			}

			break;
		case RV_QUADRATIC:
			// for each pair of Regions (account for overflow Region too!)
			for (u32Child = 0; u32Child < m_capacity; ++u32Child)
			{
				double a = m_ptrMBR[u32Child]->getArea();

				for (cIndex = u32Child + 1; cIndex <= m_capacity; ++cIndex)
				{
					// get the combined MBR of those two entries.
					Region r;
					m_ptrMBR[u32Child]->getCombinedRegion(r, *(m_ptrMBR[cIndex]));

					// find the inefficiency of grouping these entries together.
					double d = r.getArea() - a - m_ptrMBR[cIndex]->getArea();

					if (d > inefficiency)
					{
						inefficiency = d;
						index1 = u32Child;
						index2 = cIndex;
					}
				}  // for (cIndex)
			} // for (u32Child)

			break;
		default:
			throw Tools::NotSupportedException("Node::pickSeeds: Tree variant not supported.");
	}
}

void Node::condenseTree(std::stack<NodePtr>& toReinsert, id_stack& pathBuffer, NodePtr& ptrThis)
{
	uint32_t minimumLoad = static_cast<uint32_t>(std::floor(m_capacity * m_pTree->m_fillFactor));

	if (pathBuffer.empty())
	{
		// eliminate root if it has only one child.
		if (m_level != 0 && m_children == 1)
		{
			NodePtr ptrN = m_pTree->readNode(m_pIdentifier[0]);
			m_pTree->deleteNode(ptrN.get());
			ptrN->m_identifier = m_pTree->m_rootID;
			m_pTree->writeNode(ptrN.get());

			m_pTree->m_stats.m_nodesInLevel.pop_back();
			m_pTree->m_stats.m_u32TreeHeight -= 1;
			// HACK: pending deleteNode for deleted child will decrease nodesInLevel, later on.
			m_pTree->m_stats.m_nodesInLevel[m_pTree->m_stats.m_u32TreeHeight - 1] = 2;
		}
		else
		{
			// due to data removal.
			if (m_pTree->m_bTightMBRs)
			{
				for (uint32_t cDim = 0; cDim < m_nodeMBR.m_dimension; ++cDim)
				{
					m_nodeMBR.m_pLow[cDim] = std::numeric_limits<double>::max();
					m_nodeMBR.m_pHigh[cDim] = -std::numeric_limits<double>::max();

					for (uint32_t u32Child = 0; u32Child < m_children; ++u32Child)
					{
						m_nodeMBR.m_pLow[cDim] = std::min(m_nodeMBR.m_pLow[cDim], m_ptrMBR[u32Child]->m_pLow[cDim]);
						m_nodeMBR.m_pHigh[cDim] = std::max(m_nodeMBR.m_pHigh[cDim], m_ptrMBR[u32Child]->m_pHigh[cDim]);
					}
				}
			}

            // write parent node back to storage.
			m_pTree->writeNode(this);
		}
	}
	else
	{
		id_type cParent = pathBuffer.top(); pathBuffer.pop();
		NodePtr ptrParent = m_pTree->readNode(cParent);
		Index* p = static_cast<Index*>(ptrParent.get());

		// find the entry in the parent, that points to this node.
		uint32_t child;

		for (child = 0; child != p->m_children; ++child)
		{
			if (p->m_pIdentifier[child] == m_identifier) break;
		}

		if (m_children < minimumLoad)
		{
			// used space less than the minimum
			// 1. eliminate node entry from the parent. deleteEntry will fix the parent's MBR.
			p->deleteEntry(child);
			// 2. add this node to the stack in order to reinsert its entries.
			toReinsert.push(ptrThis);
		}
		else
		{
			// adjust the entry in 'p' to contain the new bounding region of this node.
			*(p->m_ptrMBR[child]) = m_nodeMBR;

			// global recalculation necessary since the MBR can only shrink in size,
			// due to data removal.
			if (m_pTree->m_bTightMBRs)
			{
				for (uint32_t cDim = 0; cDim < p->m_nodeMBR.m_dimension; ++cDim)
				{
					p->m_nodeMBR.m_pLow[cDim] = std::numeric_limits<double>::max();
					p->m_nodeMBR.m_pHigh[cDim] = -std::numeric_limits<double>::max();

					for (uint32_t u32Child = 0; u32Child < p->m_children; ++u32Child)
					{
						p->m_nodeMBR.m_pLow[cDim] = std::min(p->m_nodeMBR.m_pLow[cDim], p->m_ptrMBR[u32Child]->m_pLow[cDim]);
						p->m_nodeMBR.m_pHigh[cDim] = std::max(p->m_nodeMBR.m_pHigh[cDim], p->m_ptrMBR[u32Child]->m_pHigh[cDim]);
					}
				}
			}
		}

		// write parent node back to storage.
		m_pTree->writeNode(p);

		p->condenseTree(toReinsert, pathBuffer, ptrParent);
	}
}
