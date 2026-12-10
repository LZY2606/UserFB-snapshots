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
#include <ctime>
#include <cstdlib>
#include <cmath>

#ifndef HAVE_SRAND48
#include <spatialindex/tools/rand48.h>
#endif

#include <spatialindex/SpatialIndex.h>
#include "RandomEvictionsBuffer.h"

using namespace SpatialIndex;
using namespace SpatialIndex::StorageManager;

IBuffer* SpatialIndex::StorageManager::returnRandomEvictionsBuffer(IStorageManager& sm, Tools::PropertySet& ps)
{
	IBuffer* b = new RandomEvictionsBuffer(sm, ps);
	return b;
}

IBuffer* SpatialIndex::StorageManager::createNewRandomEvictionsBuffer(IStorageManager& sm, uint32_t capacity, bool bWriteThrough)
{
	Tools::Variant var;
	Tools::PropertySet ps;

	var.m_varType = Tools::VT_ULONG;
	var.m_val.ulVal = capacity;
	ps.setProperty("Capacity", var);

	var.m_varType = Tools::VT_BOOL;
	var.m_val.blVal = bWriteThrough;
	ps.setProperty("WriteThrough", var);

	return returnRandomEvictionsBuffer(sm, ps);
}

RandomEvictionsBuffer::RandomEvictionsBuffer(IStorageManager& sm, Tools::PropertySet& ps) : Buffer(sm, ps)
{
	srand48(static_cast<uint32_t>(time(nullptr)));
}

RandomEvictionsBuffer::~RandomEvictionsBuffer()
= default;

void RandomEvictionsBuffer::addEntry(id_type page, Entry* e)
{
	assert(m_index.size() <= m_capacity);

	if (m_index.size() == m_capacity) removeEntry();
	assert(m_index.find(page) == m_index.end());
	m_index.insert(std::pair<id_type, size_t>(page, m_entries.size()));
	m_entries.push_back(e);
	m_pages.push_back(page);
}

void RandomEvictionsBuffer::removeEntry()
{
	if (m_entries.size() == 0) return;

	double random = drand48();

	size_t entry = static_cast<size_t>(floor(static_cast<double>(m_entries.size()) * random));
	id_type page = m_pages[entry];
	Entry* e = m_entries[entry];

	if (e->m_bDirty)
	{
		m_pStorageManager->storeByteArray(page, e->m_length, e->m_pData);
	}

	delete e;
	m_index.erase(page);

	// swap with the last occupied slot to keep storage compact.
	size_t last = m_entries.size() - 1;
	if (entry != last)
	{
		m_entries[entry] = m_entries[last];
		m_pages[entry] = m_pages[last];
		m_index[m_pages[entry]] = entry;
	}
	m_entries.pop_back();
	m_pages.pop_back();
}
