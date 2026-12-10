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

#pragma once

#include <cstring>
#include <unordered_map>
#include <vector>

using namespace SpatialIndex;
using namespace SpatialIndex::StorageManager;

namespace SpatialIndex
{
	namespace StorageManager
	{
		class Buffer : public IBuffer
		{
		public:
			Buffer(IStorageManager& sm, Tools::PropertySet& ps);
				// String                   Value     Description
				// ----------------------------------------------
				// Capacity		VT_ULONG	Buffer maximum capacity.
				// WriteThrough	VT_BOOL	Enable or disable write through policy.

			~Buffer() override;

			void flush() override;
			void loadByteArray(const id_type page, uint32_t& len, uint8_t** data) override;
			void storeByteArray(id_type& page, const uint32_t len, const uint8_t* const data) override;
			void deleteByteArray(const id_type page) override;

			void clear() override;
			uint64_t getHits() override;

			// Internal fast path for the RTree implementation. Keeps the public
			// IStorageManager ownership contract unchanged while letting in-tree
			// callers avoid a buffer allocation per page read.
			// Returns a pointer owned by the buffer, valid until the next
			// buffer operation on the same thread.
			const uint8_t* loadByteArrayBorrowed(const id_type page, uint32_t& len);

		protected:
			class Entry
			{
			public:
				// Copying constructor: the caller keeps ownership of d.
				Entry(uint32_t l, const uint8_t* const d) : m_pData(nullptr), m_length(l), m_capacity(l), m_bDirty(false)
				{
					m_pData = new uint8_t[m_capacity];
					memcpy(m_pData, d, m_length);
				}

				// Adopting constructor: takes ownership of d (which the backing
				// storage manager just allocated). No extra copy.
				static Entry* adopt(uint8_t* d, uint32_t l)
				{
					Entry* e = new Entry();
					e->m_pData = d;
					e->m_length = l;
					e->m_capacity = l;
					return e;
				}

				~Entry() { delete[] m_pData; }

				// Return a buffer of at least l bytes, reusing the existing
				// allocation when it is large enough. Ownership stays with the
				// entry; the caller copies its record into the returned pointer.
				uint8_t* ensureCapacity(uint32_t l)
				{
					if (l > m_capacity)
					{
						delete[] m_pData;
						m_pData = new uint8_t[l];
						m_capacity = l;
					}
					m_length = l;
					return m_pData;
				}

				uint8_t* m_pData;
				uint32_t m_length;
				uint32_t m_capacity;
				bool m_bDirty;

			private:
				Entry() = default;
			}; // Entry

			virtual void addEntry(id_type page, Entry* pEntry) = 0;
			virtual void removeEntry() = 0;

			uint32_t m_capacity;
			bool m_bWriteThrough;
			IStorageManager* m_pStorageManager;
			// Compact slot storage: m_entries[i] is the page m_pages[i], located
			// through m_index in O(1). Eviction and deletion swap with the back.
			std::vector<Entry*> m_entries;
			std::vector<id_type> m_pages;
			std::unordered_map<id_type, size_t> m_index;
			uint64_t m_u64Hits;
		}; // Buffer
	}
}
