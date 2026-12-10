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
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
******************************************************************************/

#include <cstring>

#include <spatialindex/SpatialIndex.h>
#include "Buffer.h"

Buffer::Buffer(IStorageManager& sm, Tools::PropertySet& ps) :
	m_capacity(10),
	m_bWriteThrough(false),
	m_pStorageManager(&sm),
	m_u64Hits(0)
{
	Tools::Variant var = ps.getProperty("Capacity");
	if (var.m_varType != Tools::VT_EMPTY)
	{
		if (var.m_varType != Tools::VT_ULONG) throw Tools::IllegalArgumentException("Property Capacity must be Tools::VT_ULONG");
		m_capacity = var.m_val.ulVal;
	}

	var = ps.getProperty("WriteThrough");
	if (var.m_varType != Tools::VT_EMPTY)
	{
		if (var.m_varType != Tools::VT_BOOL) throw Tools::IllegalArgumentException("Property WriteThrough must be Tools::VT_BOOL");
		m_bWriteThrough = var.m_val.blVal;
	}

	// Avoid repeated rehashing/reallocation as the buffer fills.
	m_index.reserve(static_cast<size_t>(m_capacity) * 2 + 1);
	m_entries.reserve(m_capacity + 1);
	m_pages.reserve(m_capacity + 1);
}

Buffer::~Buffer()
{
	flush();
}

void Buffer::flush()
{
	for (size_t i = 0; i < m_entries.size(); ++i)
	{
		Entry* e = m_entries[i];
		if (e->m_bDirty)
		{
			id_type page = m_pages[i];
			m_pStorageManager->storeByteArray(page, e->m_length, e->m_pData);
		}
		delete e;
	}

	m_entries.clear();
	m_pages.clear();
	m_index.clear();
}

void Buffer::loadByteArray(const id_type page, uint32_t& len, uint8_t** data)
{
	auto it = m_index.find(page);

	if (it != m_index.end())
	{
		++m_u64Hits;
		Entry* e = m_entries[it->second];
		len = e->m_length;
		// Public contract: the caller owns the returned allocation.
		*data = new uint8_t[len];
		memcpy(*data, e->m_pData, len);
	}
	else
	{
		m_pStorageManager->loadByteArray(page, len, data);
		// The backing manager allocated *data; adopt that allocation instead
		// of copying it into yet another buffer.
		addEntry(page, Entry::adopt(*data, len));
	}
}

const uint8_t* Buffer::loadByteArrayBorrowed(const id_type page, uint32_t& len)
{
	auto it = m_index.find(page);

	if (it != m_index.end())
	{
		++m_u64Hits;
		Entry* e = m_entries[it->second];
		len = e->m_length;
		return e->m_pData;
	}

	uint8_t* data = nullptr;
	m_pStorageManager->loadByteArray(page, len, &data);
	addEntry(page, Entry::adopt(data, len));
	return data;
}

void Buffer::storeByteArray(id_type& page, const uint32_t len, const uint8_t* const data)
{
	if (page == NewPage)
	{
		m_pStorageManager->storeByteArray(page, len, data);
		assert(m_index.find(page) == m_index.end());
		addEntry(page, new Entry(len, data));
	}
	else
	{
		if (m_bWriteThrough)
		{
			m_pStorageManager->storeByteArray(page, len, data);
		}

		auto it = m_index.find(page);
		if (it != m_index.end())
		{
			// Reuse the cached entry's allocation for repeated same-page stores.
			Entry* e = m_entries[it->second];
			uint8_t* dst = e->ensureCapacity(len);
			memcpy(dst, data, len);
			if (m_bWriteThrough == false) e->m_bDirty = true;
			if (m_bWriteThrough == false) ++m_u64Hits;
		}
		else
		{
			Entry* e = new Entry(len, data);
			if (m_bWriteThrough == false) e->m_bDirty = true;
			addEntry(page, e);
		}
	}
}

void Buffer::deleteByteArray(const id_type page)
{
	auto it = m_index.find(page);
	if (it != m_index.end())
	{
		size_t slot = it->second;
		delete m_entries[slot];
		m_index.erase(it);

		// swap with the last occupied slot to keep storage compact.
		size_t last = m_entries.size() - 1;
		if (slot != last)
		{
			m_entries[slot] = m_entries[last];
			m_pages[slot] = m_pages[last];
			m_index[m_pages[slot]] = slot;
		}
		m_entries.pop_back();
		m_pages.pop_back();
	}

	m_pStorageManager->deleteByteArray(page);
}

void Buffer::clear()
{
	for (size_t i = 0; i < m_entries.size(); ++i)
	{
		Entry* e = m_entries[i];
		if (e->m_bDirty)
		{
			id_type page = m_pages[i];
			m_pStorageManager->storeByteArray(page, e->m_length, e->m_pData);
		}
		delete e;
	}

	m_entries.clear();
	m_pages.clear();
	m_index.clear();
	m_u64Hits = 0;
}

uint64_t Buffer::getHits()
{
	return m_u64Hits;
}
