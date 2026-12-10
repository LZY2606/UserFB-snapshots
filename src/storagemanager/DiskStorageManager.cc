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

#include <fstream>
#include <cstring>

// For checking if a file exists - hobu
#include <sys/stat.h>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#ifndef O_BINARY
#define O_BINARY 0
#endif
#else
#include <io.h>
#include <fcntl.h>
#define open _open
#define close _close
#define lseek _lseek
#define read _read
#define write _write
#define off_t long
#ifndef O_RDWR
#define O_RDWR _O_RDWR
#endif
#ifndef O_CREAT
#define O_CREAT _O_CREAT
#endif
#ifndef O_TRUNC
#define O_TRUNC _O_TRUNC
#endif
#ifndef O_BINARY
#define O_BINARY _O_BINARY
#endif
#endif

#ifdef WIN32
#define stat _stat64
#endif

#include <spatialindex/SpatialIndex.h>
#include "DiskStorageManager.h"
#include <spatialindex/tools/Tools.h>

using namespace SpatialIndex;
using namespace SpatialIndex::StorageManager;

bool CheckFilesExists(Tools::PropertySet& ps)
{
	bool bExists = false;

	std::string filename("");
	std::string idx("idx");
	std::string dat("dat");

	Tools::Variant idx_name;
	Tools::Variant dat_name;
	Tools::Variant fn;

	idx_name = ps.getProperty("FileNameIdx");
	dat_name = ps.getProperty("FileNameDat");
	fn = ps.getProperty("FileName");

	if (idx_name.m_varType != Tools::VT_EMPTY) dat = std::string(idx_name.m_val.pcVal);
	if (dat_name.m_varType != Tools::VT_EMPTY) idx = std::string(dat_name.m_val.pcVal);
	if (fn.m_varType != Tools::VT_EMPTY) filename = std::string(fn.m_val.pcVal);

	struct stat stats;

	std::ostringstream os;
	int ret;
	os << filename <<"."<<dat;
	std::string data_name = os.str();
	ret = stat(data_name.c_str(), &stats);

	if (ret == 0) bExists = true;

	os.str("");
	os << filename <<"."<<idx;
	std::string index_name = os.str();
	ret = stat(index_name.c_str(), &stats);

	if ((ret == 0) && (bExists == true)) bExists = true;

	return bExists;
}
SpatialIndex::IStorageManager* SpatialIndex::StorageManager::returnDiskStorageManager(Tools::PropertySet& ps)
{
	IStorageManager* sm = new DiskStorageManager(ps);
	return sm;
}

SpatialIndex::IStorageManager* SpatialIndex::StorageManager::createNewDiskStorageManager(std::string& baseName, uint32_t pageSize)
{
	Tools::Variant var;
	Tools::PropertySet ps;

	var.m_varType = Tools::VT_BOOL;
	var.m_val.blVal = true;
	ps.setProperty("Overwrite", var);
		// overwrite the file if it exists.

	var.m_varType = Tools::VT_PCHAR;
	var.m_val.pcVal = const_cast<char*>(baseName.c_str());
	ps.setProperty("FileName", var);
		// .idx and .dat extensions will be added.

	var.m_varType = Tools::VT_ULONG;
	var.m_val.ulVal = pageSize;
	ps.setProperty("PageSize", var);
		// specify the page size. Since the index may also contain user defined data
		// there is no way to know how big a single node may become. The storage manager
		// will use multiple pages per node if needed. Off course this will slow down performance.

	return returnDiskStorageManager(ps);
}

SpatialIndex::IStorageManager* SpatialIndex::StorageManager::loadDiskStorageManager(std::string& baseName)
{
	Tools::Variant var;
	Tools::PropertySet ps;

	var.m_varType = Tools::VT_PCHAR;
	var.m_val.pcVal = const_cast<char*>(baseName.c_str());
	ps.setProperty("FileName", var);
		// .idx and .dat extensions will be added.

	return returnDiskStorageManager(ps);
}

DiskStorageManager::DiskStorageManager(Tools::PropertySet& ps) : m_pageSize(0), m_nextPage(-1), m_buffer(nullptr)
{
	Tools::Variant var;

	// Open/Create flag.
	bool bOverwrite = false;
	bool bFileExists = false;
	std::streamoff length = 0;

	var = ps.getProperty("Overwrite");

	if (var.m_varType != Tools::VT_EMPTY)
	{
		if (var.m_varType != Tools::VT_BOOL)
			throw Tools::IllegalArgumentException("SpatialIndex::DiskStorageManager: Property Overwrite must be Tools::VT_BOOL");
		bOverwrite = var.m_val.blVal;
	}

	// storage filename.
	var = ps.getProperty("FileName");

	if (var.m_varType != Tools::VT_EMPTY)
	{
		if (!(var.m_varType == Tools::VT_PCHAR ||
            var.m_varType == Tools::VT_PWCHAR))
			throw Tools::IllegalArgumentException("SpatialIndex::DiskStorageManager: Property FileName must be Tools::VT_PCHAR or Tools::VT_PWCHAR");

		std::string idx("idx");
		std::string dat("dat");

		Tools::Variant idx_name = ps.getProperty("FileNameIdx");
		if (idx_name.m_varType != Tools::VT_EMPTY) idx = std::string(idx_name.m_val.pcVal);

		Tools::Variant dat_name = ps.getProperty("FileNameDat");
		if (dat_name.m_varType != Tools::VT_EMPTY) dat = std::string(dat_name.m_val.pcVal);

		std::string sIndexFile = std::string(var.m_val.pcVal) + "." + idx;
		std::string sDataFile = std::string(var.m_val.pcVal) + "." + dat;

		// check if file exists.
		bFileExists = CheckFilesExists(ps);

		// check if file can be read/written.
		if (bFileExists == true && bOverwrite == false)
		{
            std::ios_base::openmode mode = std::ios::in | std::ios::out | std::ios::binary;
			m_indexFile.open(sIndexFile.c_str(), mode);

			m_dataFd = ::open(sDataFile.c_str(), O_RDWR | O_BINARY, 0600);

			if (m_indexFile.fail() || m_dataFd < 0)
				throw Tools::IllegalArgumentException("SpatialIndex::DiskStorageManager: Index/Data file cannot be read/written.");
		}
		else
		{
            std::ios_base::openmode mode = std::ios::in | std::ios::out | std::ios::binary | std::ios::trunc;
			m_indexFile.open(sIndexFile.c_str(), mode);

			m_dataFd = ::open(sDataFile.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_BINARY, 0600);

			if (m_indexFile.fail() || m_dataFd < 0)
				throw Tools::IllegalArgumentException("SpatialIndex::DiskStorageManager: Index/Data file cannot be created.");

		}
	}
	else
	{
		throw Tools::IllegalArgumentException("SpatialIndex::DiskStorageManager: Property FileName was not specified.");
	}

	// get current length of file
	m_indexFile.seekg (0, m_indexFile.end);
	length = m_indexFile.tellg();
	m_indexFile.seekg (0, m_indexFile.beg);

	// find page size.
	if ((bOverwrite == true) || (length == 0) || (bFileExists == false))
	{
		var = ps.getProperty("PageSize");

		if (var.m_varType != Tools::VT_EMPTY)
		{
			if (var.m_varType != Tools::VT_ULONG)
				throw Tools::IllegalArgumentException("SpatialIndex::DiskStorageManager: Property PageSize must be Tools::VT_ULONG");
			m_pageSize = var.m_val.ulVal;
			m_nextPage = 0;
		}
		else
		{
			throw Tools::IllegalArgumentException("SpatialIndex::DiskStorageManager: A new storage manager is created and property PageSize was not specified.");
		}
	}
	else
	{
		m_indexFile.read(reinterpret_cast<char*>(&m_pageSize), sizeof(uint32_t));
		if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Failed reading pageSize.");

		m_indexFile.read(reinterpret_cast<char*>(&m_nextPage), sizeof(id_type));
		if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Failed reading nextPage.");
	}

	// create buffer.
	m_buffer = new uint8_t[m_pageSize];
	memset(m_buffer, 0, m_pageSize);

	if ((bOverwrite == false) && (length > 0))
	{
		uint32_t count;
		id_type page, id;

		// load empty pages in memory.
		m_indexFile.read(reinterpret_cast<char*>(&count), sizeof(uint32_t));
		if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

		for (uint32_t cCount = 0; cCount < count; ++cCount)
		{
			m_indexFile.read(reinterpret_cast<char*>(&page), sizeof(id_type));
			if (m_indexFile.fail())
				throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");
			m_emptyPages.push_back(page);
		}

		// load index table in memory.
		m_indexFile.read(reinterpret_cast<char*>(&count), sizeof(uint32_t));
		if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

		m_pageIndex.reserve(static_cast<size_t>(count) * 2 + 1);
		for (uint32_t cCount = 0; cCount < count; ++cCount)
		{
			Entry* e = new Entry();

			m_indexFile.read(reinterpret_cast<char*>(&id), sizeof(id_type));
			if (m_indexFile.fail())
				throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

			m_indexFile.read(reinterpret_cast<char*>(&(e->m_length)), sizeof(uint32_t));
			if (m_indexFile.fail())
				throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

			uint32_t count2;
			m_indexFile.read(reinterpret_cast<char*>(&count2), sizeof(uint32_t));
			if (m_indexFile.fail())
				throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

			for (uint32_t cCount2 = 0; cCount2 < count2; ++cCount2)
			{
				m_indexFile.read(reinterpret_cast<char*>(&page), sizeof(id_type));
				if (m_indexFile.fail())
					throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");
				e->m_pages.push_back(page);
			}
			m_pageIndex.emplace(id, e);
		}
	}
}

DiskStorageManager::~DiskStorageManager()
{
	flush();
	m_indexFile.close();
	if (m_dataFd >= 0) ::close(m_dataFd);
	if (m_buffer != nullptr) delete[] m_buffer;

	for (auto& v: m_pageIndex)
		delete v.second;
}

void DiskStorageManager::flush()
{
	m_indexFile.seekp(0, std::ios_base::beg);
	if (m_indexFile.fail())
		throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

	m_indexFile.write(reinterpret_cast<const char*>(&m_pageSize), sizeof(uint32_t));
	if (m_indexFile.fail())
		throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

	m_indexFile.write(reinterpret_cast<const char*>(&m_nextPage), sizeof(id_type));
	if (m_indexFile.fail())
		throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

	uint32_t count = static_cast<uint32_t>(m_emptyPages.size());
	m_indexFile.write(reinterpret_cast<const char*>(&count), sizeof(uint32_t));
	if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

	for (std::vector<id_type>::const_iterator it = m_emptyPages.begin(); it != m_emptyPages.end(); ++it)
	{
		m_indexFile.write(reinterpret_cast<const char*>(&(*it)), sizeof(id_type));
		if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");
	}

	count = static_cast<uint32_t>(m_pageIndex.size());
	m_indexFile.write(reinterpret_cast<const char*>(&count), sizeof(uint32_t));
	if (m_indexFile.fail())
		throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

	// Emit page records in ascending id order, matching the previous ordered
	// map output so the on-disk index layout stays deterministic.
	std::vector<id_type> ordered;
	ordered.reserve(m_pageIndex.size());
	for (auto& kv : m_pageIndex) ordered.push_back(kv.first);
	std::sort(ordered.begin(), ordered.end());

	for (size_t cRec = 0; cRec < ordered.size(); ++cRec)
	{
		Entry* e = m_pageIndex.find(ordered[cRec])->second;
		m_indexFile.write(reinterpret_cast<const char*>(&ordered[cRec]), sizeof(id_type));
		if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

		m_indexFile.write(reinterpret_cast<const char*>(&(e->m_length)), sizeof(uint32_t));
		if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

		count = static_cast<uint32_t>(e->m_pages.size());
		m_indexFile.write(reinterpret_cast<const char*>(&count), sizeof(uint32_t));
		if (m_indexFile.fail())
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");

		for (uint32_t cIndex = 0; cIndex < count; ++cIndex)
		{
			m_indexFile.write(reinterpret_cast<const char*>(&(e->m_pages[cIndex])), sizeof(id_type));
			if (m_indexFile.fail())
				throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted storage manager index file.");
		}
	}

	m_indexFile.flush();
	// Data pages are written through position-independent pwrite(), which
	// already hands each page to the OS, so no separate data-file flush is
	// needed. This mirrors the original fstream (non-fsync) semantics.
}

ssize_t DiskStorageManager::readPage(uint8_t* buf, uint32_t pageSize, id_type page) const
{
	const off_t offset = static_cast<off_t>(page) * pageSize;
#ifdef _WIN32
	if (::lseek(m_dataFd, offset, SEEK_SET) != offset) return -1;
	return ::read(m_dataFd, buf, pageSize);
#else
	return ::pread(m_dataFd, buf, pageSize, offset);
#endif
}

ssize_t DiskStorageManager::writePage(const uint8_t* buf, uint32_t pageSize, id_type page)
{
	const off_t offset = static_cast<off_t>(page) * pageSize;
#ifdef _WIN32
	if (::lseek(m_dataFd, offset, SEEK_SET) != offset) return -1;
	return ::write(m_dataFd, buf, pageSize);
#else
	return ::pwrite(m_dataFd, buf, pageSize, offset);
#endif
}

void DiskStorageManager::loadByteArray(const id_type page, uint32_t& len, uint8_t** data)
{
	auto it = m_pageIndex.find(page);

	if (it == m_pageIndex.end())
		throw InvalidPageException(page);

	std::vector<id_type>& pages = (*it).second->m_pages;
	uint32_t cNext = 0;
	uint32_t cTotal = static_cast<uint32_t>(pages.size());

	len = (*it).second->m_length;
	*data = new uint8_t[len];

	uint8_t* ptr = *data;
	uint32_t cLen;
	uint32_t cRem = len;

	do
	{
		cLen = (cRem > m_pageSize) ? m_pageSize : cRem;

		// Position-independent read: one syscall instead of seek + read.
		ssize_t n = readPage(m_buffer, m_pageSize, pages[cNext]);
		if (n < 0 || static_cast<uint32_t>(n) < m_pageSize)
			throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted data file.");

		memcpy(ptr, m_buffer, cLen);

		ptr += cLen;
		cRem -= cLen;
		++cNext;
	}
	while (cNext < cTotal);
}

void DiskStorageManager::storeByteArray(id_type& page, const uint32_t len, const uint8_t* const data)
{
	if (page == NewPage)
	{
		Entry* e = new Entry();
		e->m_length = len;

		const uint8_t* ptr = data;
		id_type cPage;
		uint32_t cRem = len;
		uint32_t cLen;

		while (cRem > 0)
		{
			if (! m_emptyPages.empty())
			{
				cPage = m_emptyPages.back();
				m_emptyPages.pop_back();
			}
			else
			{
				cPage = m_nextPage;
				++m_nextPage;
			}

			cLen = (cRem > m_pageSize) ? m_pageSize : cRem;
			memcpy(m_buffer, ptr, cLen);

			ssize_t w = writePage(m_buffer, m_pageSize, cPage);
			if (w < 0 || static_cast<uint32_t>(w) < m_pageSize)
				throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted data file.");

			ptr += cLen;
			cRem -= cLen;
			e->m_pages.push_back(cPage);
		}

		page = e->m_pages[0];
		m_pageIndex.emplace(page, e);
	}
	else
	{
		// find the entry.
		auto it = m_pageIndex.find(page);

		// check if it exists.
		if (it == m_pageIndex.end())
			throw InvalidPageException(page);

		// Mutate the existing Entry in place. The number of backing pages is
		// ceil(len/pageSize); reuse the recorded pages for the prefix and free
		// any tail, or pull extra pages only when the record grew. Avoids an
		// Entry allocation and a hash erase/re-insert on every update.
		Entry* e = (*it).second;
		const size_t oldPageCount = e->m_pages.size();
		e->m_length = len;

		const uint8_t* ptr = data;
		uint32_t cRem = len;
		size_t cNext = 0;

		while (cRem > 0)
		{
			id_type cPage;
			if (cNext < oldPageCount)
			{
				cPage = e->m_pages[cNext];
			}
			else if (! m_emptyPages.empty())
			{
				cPage = m_emptyPages.back();
				m_emptyPages.pop_back();
			}
			else
			{
				cPage = m_nextPage;
				++m_nextPage;
			}

			uint32_t cLen = (cRem > m_pageSize) ? m_pageSize : cRem;
			memcpy(m_buffer, ptr, cLen);

			ssize_t w = writePage(m_buffer, m_pageSize, cPage);
			if (w < 0 || static_cast<uint32_t>(w) < m_pageSize)
				throw Tools::IllegalStateException("SpatialIndex::DiskStorageManager: Corrupted data file.");

			ptr += cLen;
			cRem -= cLen;

			if (cNext < oldPageCount) e->m_pages[cNext] = cPage;
			else e->m_pages.push_back(cPage);
			++cNext;
		}

		// Release any pages no longer needed if the record shrank.
		while (e->m_pages.size() > cNext)
		{
			m_emptyPages.push_back(e->m_pages.back());
			e->m_pages.pop_back();
		}
	}
}

void DiskStorageManager::deleteByteArray(const id_type page)
{
	auto it = m_pageIndex.find(page);

	if (it == m_pageIndex.end())
		throw InvalidPageException(page);

	for (uint32_t cIndex = 0; cIndex < (*it).second->m_pages.size(); ++cIndex)
	{
		m_emptyPages.push_back((*it).second->m_pages[cIndex]);
	}

	delete (*it).second;
	m_pageIndex.erase(it);
}
