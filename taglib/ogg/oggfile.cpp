/***************************************************************************
    copyright            : (C) 2002 - 2008 by Scott Wheeler
    email                : wheeler@kde.org
 ***************************************************************************/

/***************************************************************************
 *   This library is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU Lesser General Public License version   *
 *   2.1 as published by the Free Software Foundation.                     *
 *                                                                         *
 *   This library is distributed in the hope that it will be useful, but   *
 *   WITHOUT ANY WARRANTY; without even the implied warranty of            *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU     *
 *   Lesser General Public License for more details.                       *
 *                                                                         *
 *   You should have received a copy of the GNU Lesser General Public      *
 *   License along with this library; if not, write to the Free Software   *
 *   Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA         *
 *   02110-1301  USA                                                       *
 *                                                                         *
 *   Alternatively, this file is available under the Mozilla Public        *
 *   License Version 1.1.  You may obtain a copy of the License at         *
 *   http://www.mozilla.org/MPL/                                           *
 ***************************************************************************/

#include <algorithm>
#include <vector>

#include <tbytevectorlist.h>
#include <tmap.h>
#include <tstring.h>
#include <tdebug.h>

#include "oggfile.h"
#include "oggpage.h"
#include "oggpageheader.h"

using namespace TagLib;

namespace
{
  // Returns the first packet index of the right next page to the given one.
  unsigned int nextPacketIndex(const Ogg::Page *page)
  {
    if(page->header()->lastPacketCompleted())
      return page->firstPacketIndex() + page->packetCount();
    return page->firstPacketIndex() + page->packetCount() - 1;
  }

  // The seven bytes that identify a Vorbis identification header packet
  // (packet type 0x01 followed by "vorbis").
  const char vorbisIdentificationID[] = { 0x01, 'v', 'o', 'r', 'b', 'i', 's', 0 };
}  // namespace

// A lightweight, body-free description of one physical Ogg page gathered
// while scanning a multiplexed file.
struct OggPageRecord
{
  long offset;
  int totalSize;
  unsigned int serial;
  int sequence;
  long long granule;
  unsigned char typeFlags;
  bool firstPacketContinued;
  bool firstPageOfStream;
  bool lastPageOfStream;
  bool lastPacketCompleted;
  List<int> packetSizes;
};

class Ogg::File::FilePrivate
{
public:
  FilePrivate() :
    firstPageHeader(0),
    lastPageHeader(0),
    serialMode(false),
    selectedSerial(0),
    serialIndexReady(false)
  {
    pages.setAutoDelete(true);
  }

  ~FilePrivate()
  {
    delete firstPageHeader;
    delete lastPageHeader;
  }

  void clearCachedHeaders()
  {
    delete firstPageHeader;
    delete lastPageHeader;
    firstPageHeader = 0;
    lastPageHeader = 0;
  }

  unsigned int streamSerialNumber;
  List<Page *> pages;
  PageHeader *firstPageHeader;
  PageHeader *lastPageHeader;
  Map<unsigned int, ByteVector> dirtyPackets;

  // Explicit-serial (multiplexed) mode.
  bool serialMode;
  unsigned int selectedSerial;
  bool serialIndexReady;

  // One record per physical page in file order, and indices into \a records
  // for the pages belonging to the selected serial, in physical (and hence
  // sequence) order.
  std::vector<OggPageRecord> records;
  std::vector<size_t> targetRecords;
};

////////////////////////////////////////////////////////////////////////////////
// public members
////////////////////////////////////////////////////////////////////////////////

Ogg::File::~File()
{
  delete d;
}

ByteVector Ogg::File::packet(unsigned int i)
{
  // Check to see if we're called setPacket() for this packet since the last
  // save:

  if(d->dirtyPackets.contains(i))
    return d->dirtyPackets[i];

  if(d->serialMode) {
    // In explicit-serial mode the complete index of the selected logical
    // stream is built up front, so every packet index is addressable.
    if(!ensureSerialIndex()) {
      debug("Ogg::File::packet() -- Could not index the selected stream.");
      return ByteVector();
    }
  }
  else if(!readPages(i)) {
    // If we haven't indexed the page where the packet we're interested in
    // starts, begin reading pages until we have.  Note that readPages()
    // returns false once the EOS page has been appended; the page list is
    // still usable and a subsequent call indexes nothing new.
    debug("Ogg::File::packet() -- Could not find the requested packet.");
    return ByteVector();
  }

  return assemblePacket(i);
}

ByteVector Ogg::File::assemblePacket(unsigned int i)
{
  // Look for the first page in which the requested packet starts.

  List<Page *>::ConstIterator it = d->pages.begin();
  while(it != d->pages.end() && (*it)->containsPacket(i) == Page::DoesNotContainPacket)
    ++it;

  if(it == d->pages.end())
    return ByteVector();

  // If the packet is completely contained in the first page that it's in.

  // If the packet is *not* completely contained in the first page that it's a
  // part of then that packet trails off the end of the page.  Continue appending
  // the pages' packet data until we hit a page that either does not end with the
  // packet that we're fetching or where the last packet is complete.

  ByteVector packet = (*it)->packets()[i - (*it)->firstPacketIndex()];

  while(nextPacketIndex(*it) <= i) {
    ++it;
    if(it == d->pages.end())
      break;
    packet.append((*it)->packets().front());
  }

  return packet;
}

void Ogg::File::setPacket(unsigned int i, const ByteVector &p)
{
  if(d->serialMode) {
    if(!ensureSerialIndex()) {
      debug("Ogg::File::setPacket() -- Could not index the selected stream.");
      return;
    }
  }
  else if(!readPages(i)) {
    debug("Ogg::File::setPacket() -- Could not set the requested packet.");
    return;
  }

  d->dirtyPackets[i] = p;
}

const Ogg::PageHeader *Ogg::File::firstPageHeader()
{
  if(d->serialMode) {
    if(!d->firstPageHeader) {
      if(!ensureSerialIndex() || d->targetRecords.empty())
        return 0;

      d->firstPageHeader = new PageHeader(this, d->records[d->targetRecords.front()].offset);
    }

    return d->firstPageHeader->isValid() ? d->firstPageHeader : 0;
  }

  if(!d->firstPageHeader) {
    const long firstPageHeaderOffset = find("OggS");
    if(firstPageHeaderOffset < 0)
      return 0;

    d->firstPageHeader = new PageHeader(this, firstPageHeaderOffset);
  }

  return d->firstPageHeader->isValid() ? d->firstPageHeader : 0;
}

const Ogg::PageHeader *Ogg::File::lastPageHeader()
{
  if(d->serialMode) {
    if(!d->lastPageHeader) {
      if(!ensureSerialIndex() || d->targetRecords.empty())
        return 0;

      d->lastPageHeader = new PageHeader(this, d->records[d->targetRecords.back()].offset);
    }

    return d->lastPageHeader->isValid() ? d->lastPageHeader : 0;
  }

  if(!d->lastPageHeader) {
    const long lastPageHeaderOffset = rfind("OggS");
    if(lastPageHeaderOffset < 0)
      return 0;

    d->lastPageHeader = new PageHeader(this, lastPageHeaderOffset);
  }

  return d->lastPageHeader->isValid() ? d->lastPageHeader : 0;
}

long Ogg::File::streamPageBytes()
{
  if(!d->serialMode)
    return length();

  if(!ensureSerialIndex())
    return length();

  long total = 0;
  for(std::vector<size_t>::const_iterator it = d->targetRecords.begin();
      it != d->targetRecords.end(); ++it)
    total += d->records[*it].totalSize;

  return total;
}

bool Ogg::File::serialSelected() const
{
  return d->serialMode;
}

bool Ogg::File::save()
{
  if(readOnly()) {
    debug("Ogg::File::save() - Cannot save to a read only file.");
    return false;
  }

  if(d->serialMode)
    return saveSerialStream();

  Map<unsigned int, ByteVector>::ConstIterator it;
  for(it = d->dirtyPackets.begin(); it != d->dirtyPackets.end(); ++it)
    writePacket(it->first, it->second);

  d->dirtyPackets.clear();

  return true;
}

////////////////////////////////////////////////////////////////////////////////
// protected members
////////////////////////////////////////////////////////////////////////////////

Ogg::File::File(FileName file) :
  TagLib::File(file),
  d(new FilePrivate())
{
}

Ogg::File::File(IOStream *stream) :
  TagLib::File(stream),
  d(new FilePrivate())
{
}

Ogg::File::File(FileName file, unsigned int serial) :
  TagLib::File(file),
  d(new FilePrivate())
{
  d->serialMode = true;
  d->selectedSerial = serial;
}

Ogg::File::File(IOStream *stream, unsigned int serial) :
  TagLib::File(stream),
  d(new FilePrivate())
{
  d->serialMode = true;
  d->selectedSerial = serial;
}

////////////////////////////////////////////////////////////////////////////////
// serial (multiplexed stream) support
////////////////////////////////////////////////////////////////////////////////

void Ogg::File::invalidateSerialIndex()
{
  // Deleting the page list drops the Page objects (and their headers).
  d->pages.clear();
  d->clearCachedHeaders();
  d->records.clear();
  d->targetRecords.clear();
  d->serialIndexReady = false;
}

bool Ogg::File::indexSerialStream()
{
  invalidateSerialIndex();

  const long fileSize = length();
  long offset = 0;

  // Walk the physical file page by page.  Only the fixed header and the
  // segment table are parsed here; page bodies stay on disk until a packet is
  // actually requested or a page has to be checksum-patched.
  while(offset < fileSize) {
    PageHeader header(this, offset);
    if(!header.isValid()) {
      debug("Ogg::File::indexSerialStream() -- invalid page header at offset " +
            String::number(offset));
      return false;
    }

    OggPageRecord record;
    record.offset = offset;
    record.totalSize = header.size() + header.dataSize();
    record.serial = header.streamSerialNumber();
    record.sequence = header.pageSequenceNumber();
    record.granule = header.absoluteGranularPosition();
    record.typeFlags = 0;
    if(header.firstPacketContinued())
      record.typeFlags |= 0x01;
    if(header.firstPageOfStream() || header.pageSequenceNumber() == 0)
      record.typeFlags |= 0x02;
    if(header.lastPageOfStream())
      record.typeFlags |= 0x04;
    record.firstPacketContinued = header.firstPacketContinued();
    record.firstPageOfStream = header.firstPageOfStream();
    record.lastPageOfStream = header.lastPageOfStream();
    record.lastPacketCompleted = header.lastPacketCompleted();
    record.packetSizes = header.packetSizes();

    const size_t recordIndex = d->records.size();
    d->records.push_back(record);

    if(record.serial == d->selectedSerial)
      d->targetRecords.push_back(recordIndex);

    if(record.totalSize <= 0)
      return false;

    offset += record.totalSize;
  }

  // Build the Page list for the selected logical stream and assign global
  // packet indices using the same continuation convention as the legacy
  // sequential reader.
  unsigned int packetIndex = 0;
  for(std::vector<size_t>::const_iterator it = d->targetRecords.begin();
      it != d->targetRecords.end(); ++it) {
    const OggPageRecord &record = d->records[*it];

    Page *page = new Page(this, record.offset);
    if(!page->header()->isValid()) {
      delete page;
      return false;
    }

    page->setFirstPacketIndex(packetIndex);
    d->pages.append(page);

    packetIndex = nextPacketIndex(page);
  }

  d->serialIndexReady = true;
  return true;
}

bool Ogg::File::ensureSerialIndex()
{
  if(d->serialIndexReady)
    return true;
  return indexSerialStream();
}

bool Ogg::File::validateSerialLayout(int &headerPageCount)
{
  if(!ensureSerialIndex() || d->targetRecords.empty() || d->pages.isEmpty())
    return false;

  const std::vector<OggPageRecord> &records = d->records;
  const std::vector<size_t> &target = d->targetRecords;
  const int count = static_cast<int>(target.size());

  // Page sequence numbers must be continuous from zero and follow physical
  // order for the selected serial.  BOS/EOS flags must sit on the first and
  // last target pages only.
  for(int k = 0; k < count; ++k) {
    const OggPageRecord &page = records[target[k]];

    if(page.sequence != k)
      return false;

    if(k == 0) {
      if(!(page.typeFlags & 0x02) || (page.typeFlags & 0x01))
        return false;
    }
    else if(page.typeFlags & 0x02) {
      return false;
    }

    if(k == count - 1) {
      if(!(page.typeFlags & 0x04))
        return false;
    }
    else if(page.typeFlags & 0x04) {
      return false;
    }
  }

  // Continuation flags must agree with whether the previous target page ended
  // on an unfinished packet (its last lacing value was 255).
  for(int k = 0; k + 1 < count; ++k) {
    const OggPageRecord &previous = records[target[k]];
    const OggPageRecord &current = records[target[k + 1]];

    const bool previousPacketUnfinished = !previous.lastPacketCompleted;
    const bool currentIsContinuation = (current.typeFlags & 0x01) != 0;

    if(previousPacketUnfinished != currentIsContinuation)
      return false;
  }

  // The stream must not end with a packet that is still incomplete (a residual
  // packet on the EOS page).
  if(!records[target[count - 1]].lastPacketCompleted)
    return false;

  // The BOS page must carry the Vorbis identification packet alone.
  const ByteVector identification = packet(0);
  if(identification.size() < 7 || identification.mid(0, 7) != vorbisIdentificationID)
    return false;

  if(d->pages.size() != static_cast<unsigned int>(count))
    return false;

  // Locate the page on which packet 2 (the Vorbis setup header) ends using
  // the same page/packet mapping as packet().
  List<Page *>::ConstIterator it = d->pages.begin();
  while(it != d->pages.end() && (*it)->containsPacket(2) == Page::DoesNotContainPacket)
    ++it;

  if(it == d->pages.end())
    return false;

  while(nextPacketIndex(*it) <= 2) {
    ++it;
    if(it == d->pages.end())
      return false;
  }

  Page *setupEndPage = *it;

  int setupEndIndex = -1;
  for(unsigned int k = 0; k < d->pages.size(); ++k) {
    if(d->pages[k] == setupEndPage) {
      setupEndIndex = static_cast<int>(k);
      break;
    }
  }

  // The setup header is the last packet on its completion page and the page
  // ends exactly with it; the next target page is the first audio page and
  // starts a fresh packet.  At least one audio page must follow.
  if(setupEndIndex <= 0 || setupEndIndex + 1 >= count)
    return false;

  const PageHeader *setupHeader = setupEndPage->header();
  if(!setupHeader->lastPacketCompleted())
    return false;

  const int lastChunkPacketIndex =
      setupEndPage->firstPacketIndex() + static_cast<int>(setupEndPage->packetCount()) - 1;
  if(lastChunkPacketIndex != 2)
    return false;

  const Page *firstAudioPage = d->pages[static_cast<unsigned int>(setupEndIndex + 1)];
  if(firstAudioPage->header()->firstPacketContinued())
    return false;

  headerPageCount = setupEndIndex;
  return true;
}

void Ogg::File::patchPageSequenceAndChecksum(long pageOffset, int pageSize,
                                            int newSequence)
{
  seek(pageOffset);
  const ByteVector page = readBlock(static_cast<unsigned long>(pageSize));
  if(static_cast<int>(page.size()) != pageSize) {
    debug("Ogg::File::patchPageSequenceAndChecksum() -- short page read");
    return;
  }

  // Build the corrected 8-byte sequence-number + checksum field.  The checksum
  // is computed over the whole page with the checksum bytes zeroed and the new
  // sequence number in place.
  ByteVector corrected = page;
  const ByteVector sequenceBytes = ByteVector::fromUInt(static_cast<unsigned int>(newSequence), false);
  std::copy(sequenceBytes.begin(), sequenceBytes.end(), corrected.begin() + 18);
  corrected[22] = 0;
  corrected[23] = 0;
  corrected[24] = 0;
  corrected[25] = 0;

  const ByteVector checksumBytes = ByteVector::fromUInt(corrected.checksum(), false);

  seek(pageOffset + 18);
  writeBlock(sequenceBytes);
  seek(pageOffset + 22);
  writeBlock(checksumBytes);
}

bool Ogg::File::saveSerialStream()
{
  if(!d->dirtyPackets.contains(1)) {
    d->dirtyPackets.clear();
    return true;
  }

  int oldHeaderPageCount = 0;

  // Every structural check and every byte needed for the rewrite is gathered
  // before the first write, so a rejected file is left completely untouched.
  if(!ensureSerialIndex() || !validateSerialLayout(oldHeaderPageCount)) {
    debug("Ogg::File::saveSerialStream() -- selected stream failed validation");
    return false;
  }

  const ByteVector newCommentPacket = d->dirtyPackets[1];
  const ByteVector setupPacket = packet(2);
  if(newCommentPacket.isEmpty() || setupPacket.isEmpty())
    return false;

  // Re-render the comment and the preserved setup packet as the replacement
  // header group.  Pagination starts at sequence one (the BOS page, sequence
  // zero, is never touched) and uses the target serial.  The paginator sets
  // continuation flags and -1/0 granule positions for unfinished/completed
  // header pages.
  ByteVectorList headerPackets;
  headerPackets.append(newCommentPacket);
  headerPackets.append(setupPacket);

  List<Page *> newHeaderPages = Page::paginate(headerPackets,
                                                Page::SinglePagePerGroup,
                                                d->selectedSerial,
                                                1,
                                                false,
                                                true,
                                                false);
  newHeaderPages.setAutoDelete(true);

  ByteVector newHeaderData;
  int newHeaderPageCount = 0;
  for(List<Page *>::ConstIterator it = newHeaderPages.begin();
      it != newHeaderPages.end(); ++it) {
    newHeaderData.append((*it)->render());
    ++newHeaderPageCount;
  }

  // The old header pages to replace are target pages 1..oldHeaderPageCount
  // (sequence numbers 1..setup-end).  Collect their original physical ranges.
  struct HeaderRange {
    long offset;
    int size;
  };
  std::vector<HeaderRange> oldHeaderRanges;
  for(int k = 1; k <= oldHeaderPageCount; ++k) {
    const OggPageRecord &record = d->records[d->targetRecords[static_cast<size_t>(k)]];
    HeaderRange range;
    range.offset = record.offset;
    range.size = record.totalSize;
    oldHeaderRanges.push_back(range);
  }

  if(oldHeaderRanges.empty() || newHeaderData.isEmpty())
    return false;

  // Splice the replacement in without touching interleaved foreign pages:
  // remove every superseded header page except the first one, working from the
  // highest offset down so the coordinates of not-yet-removed pages stay
  // valid, then overwrite the first old header page with all new header pages.
  for(int k = static_cast<int>(oldHeaderRanges.size()) - 1; k >= 1; --k)
    removeBlock(static_cast<unsigned long>(oldHeaderRanges[k].offset),
                static_cast<unsigned long>(oldHeaderRanges[k].size));

  insert(newHeaderData,
         static_cast<unsigned long>(oldHeaderRanges[0].offset),
         static_cast<unsigned long>(oldHeaderRanges[0].size));

  // Re-index the rewritten file.  The new header pages already carry their
  // final sequence numbers and checksums; the preserved audio pages still carry
  // their old sequence numbers and must be renumbered by their position in the
  // continuous target sequence, patching only the sequence and checksum bytes.
  invalidateSerialIndex();
  if(!ensureSerialIndex())
    return false;

  const int newTargetCount = static_cast<int>(d->targetRecords.size());
  for(int k = 0; k < newTargetCount; ++k) {
    const OggPageRecord &record = d->records[d->targetRecords[static_cast<size_t>(k)]];

    if(record.sequence == k)
      continue;

    patchPageSequenceAndChecksum(record.offset, record.totalSize, k);
  }

  // Drop the index rebuilt for patching so the next packet()/header() call
  // observes the final on-disk state.
  invalidateSerialIndex();

  d->dirtyPackets.clear();
  return true;
}

////////////////////////////////////////////////////////////////////////////////
// private members
////////////////////////////////////////////////////////////////////////////////

bool Ogg::File::readPages(unsigned int i)
{
  while(true) {
    unsigned int packetIndex;
    long offset;

    if(d->pages.isEmpty()) {
      packetIndex = 0;
      offset = find("OggS");
      if(offset < 0)
        return false;
    }
    else {
      const Page *page = d->pages.back();
      packetIndex = nextPacketIndex(page);
      offset = page->fileOffset() + page->size();
    }

    // Enough pages have been fetched.

    if(packetIndex > i)
      return true;

    // Read the next page and add it to the page list.

    Page *nextPage = new Page(this, offset);
    if(!nextPage->header()->isValid()) {
      delete nextPage;
      return false;
    }

    nextPage->setFirstPacketIndex(packetIndex);
    d->pages.append(nextPage);

    if(nextPage->header()->lastPageOfStream())
      return false;
  }
}

void Ogg::File::writePacket(unsigned int i, const ByteVector &packet)
{
  if(!readPages(i)) {
    debug("Ogg::File::writePacket() -- Could not find the requested packet.");
    return;
  }

  // Look for the pages where the requested packet should belong to.

  List<Page *>::ConstIterator it = d->pages.begin();
  while((*it)->containsPacket(i) == Page::DoesNotContainPacket)
    ++it;

  const Page *firstPage = *it;

  while(nextPacketIndex(*it) <= i)
    ++it;

  const Page *lastPage = *it;

  // Replace the requested packet and create new pages to replace the located pages.

  ByteVectorList packets = firstPage->packets();
  packets[i - firstPage->firstPacketIndex()] = packet;

  if(firstPage != lastPage && lastPage->packetCount() > 1) {
    ByteVectorList lastPagePackets = lastPage->packets();
    lastPagePackets.erase(lastPagePackets.begin());
    packets.append(lastPagePackets);
  }

  // TODO: This pagination method isn't accurate for what's being done here.
  // This should account for real possibilities like non-aligned packets and such.

  List<Page *> pages = Page::paginate(packets,
                                      Page::SinglePagePerGroup,
                                      firstPage->header()->streamSerialNumber(),
                                      firstPage->pageSequenceNumber(),
                                      firstPage->header()->firstPacketContinued(),
                                      lastPage->header()->lastPacketCompleted());
  pages.setAutoDelete(true);

  // Write the pages.

  ByteVector data;
  for(it = pages.begin(); it != pages.end(); ++it)
    data.append((*it)->render());

  const unsigned long originalOffset = firstPage->fileOffset();
  const unsigned long originalLength = lastPage->fileOffset() + lastPage->size() - originalOffset;

  insert(data, originalOffset, originalLength);

  // Renumber the following pages if the pages have been split or merged.

  const int numberOfNewPages
    = pages.back()->pageSequenceNumber() - lastPage->pageSequenceNumber();

  if(numberOfNewPages != 0) {
    long pageOffset = originalOffset + data.size();

    while(true) {
      Page page(this, pageOffset);
      if(!page.header()->isValid())
        break;

      page.setPageSequenceNumber(page.pageSequenceNumber() + numberOfNewPages);
      const ByteVector data = page.render();

      seek(pageOffset + 18);
      writeBlock(data.mid(18, 8));

      if(page.header()->lastPageOfStream())
        break;

      pageOffset += page.size();
    }
  }

  // Discard all the pages to keep them up-to-date by fetching them again.

  d->pages.clear();
}
