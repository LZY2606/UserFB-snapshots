/***************************************************************************
 * tests/mux_comment.cpp
 *
 * Task test for serial-selective Vorbis comment rewriting in multiplexed
 * Ogg files.  This file has no main(): task_support/driver.c provides it and
 * links the task_cases table below.
 *
 * The fixture files are built at runtime from the real Vorbis identification,
 * comment and setup headers and the real audio packets shipped in
 * tests/data/empty.ogg.  Page headers, lacing tables, CRCs and packet
 * sequences are interpreted independently of TagLib's Ogg parser, and the
 * bypass/audio bytes are compared verbatim after every rewrite.
 ***************************************************************************/

#include "task_support/check.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <errno.h>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <tbytevector.h>
#include <tbytevectorstream.h>
#include <tstring.h>
#include <oggpageheader.h>
#include <vorbisfile.h>
#include <xiphcomment.h>

using namespace TagLib;

namespace mx {

typedef std::vector<unsigned char> U8Vec;

uint32_t crcTable[256];
bool crcTableReady = false;

void initCrcTable()
{
  if(crcTableReady)
    return;
  for(uint32_t i = 0; i < 256; ++i) {
    uint32_t r = i << 24;
    for(int b = 0; b < 8; ++b)
      r = (r & 0x80000000u) ? ((r << 1) ^ 0x04c11db7u) : (r << 1);
    crcTable[i] = r;
  }
  crcTableReady = true;
}

// The Ogg page checksum: CRC-32 with polynomial 0x04c11db7, no reflection,
// initial value zero and no final xor.
uint32_t oggCrc(const unsigned char *p, size_t n)
{
  initCrcTable();
  uint32_t c = 0;
  for(size_t i = 0; i < n; ++i)
    c = ((c << 8) & 0xffffffffu) ^ crcTable[((c >> 24) & 0xffu) ^ p[i]];
  return c;
}

uint32_t le32(const char *p)
{
  const unsigned char *b = reinterpret_cast<const unsigned char *>(p);
  return static_cast<uint32_t>(b[0]) |
         (static_cast<uint32_t>(b[1]) << 8) |
         (static_cast<uint32_t>(b[2]) << 16) |
         (static_cast<uint32_t>(b[3]) << 24);
}

int64_t le64(const char *p)
{
  uint64_t v = 0;
  const unsigned char *b = reinterpret_cast<const unsigned char *>(p);
  for(int i = 0; i < 8; ++i)
    v |= static_cast<uint64_t>(b[i]) << (8 * i);
  return static_cast<int64_t>(v);
}

void putLe32(ByteVector &out, uint32_t v)
{
  unsigned char b[4];
  for(int i = 0; i < 4; ++i)
    b[i] = static_cast<unsigned char>((v >> (8 * i)) & 0xffu);
  out.append(ByteVector(reinterpret_cast<const char *>(b), 4));
}

void putLe64(ByteVector &out, int64_t v)
{
  unsigned char b[8];
  const uint64_t u = static_cast<uint64_t>(v);
  for(int i = 0; i < 8; ++i)
    b[i] = static_cast<unsigned char>((u >> (8 * i)) & 0xffu);
  out.append(ByteVector(reinterpret_cast<const char *>(b), 8));
}

ByteVector bytesFromStdString(const std::string &s)
{
  return ByteVector(s.data(), static_cast<unsigned int>(s.size()));
}

std::string readFile(const std::string &path)
{
  std::ifstream in(path.c_str(), std::ios::binary);
  if(!in)
    return std::string();
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

bool fileExists(const std::string &path)
{
  FILE *f = std::fopen(path.c_str(), "rb");
  if(f) {
    std::fclose(f);
    return true;
  }
  return false;
}

std::string findEmptyOgg()
{
  const std::string candidates[] = {
    "tests/data/empty.ogg",
    "../tests/data/empty.ogg",
    "../../tests/data/empty.ogg"
  };
  for(size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
    if(fileExists(candidates[i]))
      return candidates[i];
  }
  const std::string self = __FILE__;
  const size_t slash = self.find_last_of("/\\");
  if(slash != std::string::npos) {
    const std::string alongside = self.substr(0, slash) + "/data/empty.ogg";
    if(fileExists(alongside))
      return alongside;
  }
  return "tests/data/empty.ogg";
}

struct Page {
  size_t offset;
  ByteVector raw;
  uint32_t serial;
  uint32_t seq;
  int64_t granule;
  unsigned char type;
  U8Vec lacing;
  bool crcOk;
};

// Independently walk every Ogg page in \a data.  Returns false if the bytes
// do not form a complete chain of well-formed pages.
bool parsePages(const ByteVector &data, std::vector<Page> &pages)
{
  pages.clear();
  const size_t n = static_cast<size_t>(data.size());
  size_t off = 0;
  while(off < n) {
    if(n - off < 27 || std::memcmp(data.data() + off, "OggS", 4) != 0)
      return false;

    const unsigned char nseg = static_cast<unsigned char>(data[off + 26]);
    if(nseg < 1 || off + 27 + nseg > n)
      return false;

    U8Vec lacing(nseg);
    size_t bodySize = 0;
    for(unsigned i = 0; i < nseg; ++i) {
      lacing[i] = static_cast<unsigned char>(data[off + 27 + i]);
      bodySize += lacing[i];
    }

    const size_t pageSize = 27 + nseg + bodySize;
    if(off + pageSize > n)
      return false;

    Page page;
    page.offset = off;
    page.raw = data.mid(static_cast<unsigned int>(off),
                        static_cast<unsigned int>(pageSize));
    page.type = static_cast<unsigned char>(data[off + 5]);
    page.granule = le64(data.data() + off + 6);
    page.serial = le32(data.data() + off + 14);
    page.seq = le32(data.data() + off + 18);
    page.lacing = lacing;

    ByteVector crcZeroed = page.raw;
    crcZeroed[22] = 0;
    crcZeroed[23] = 0;
    crcZeroed[24] = 0;
    crcZeroed[25] = 0;
    const uint32_t calculated = oggCrc(
        reinterpret_cast<const unsigned char *>(crcZeroed.data()),
        static_cast<size_t>(crcZeroed.size()));
    page.crcOk = (calculated == le32(page.raw.data() + 22));

    pages.push_back(page);
    off += pageSize;
  }
  return true;
}

// Reassemble the packets of one serial from parsed pages, following lacing
// continuation across page boundaries (the independent packet sequence).
std::vector<ByteVector> reassemblePackets(const std::vector<Page> &pages,
                                          uint32_t serial,
                                          const ByteVector &file)
{
  std::vector<ByteVector> packets;
  ByteVector current;

  for(size_t p = 0; p < pages.size(); ++p) {
    const Page &page = pages[p];
    if(page.serial != serial)
      continue;

    size_t bodyPos = page.offset + 27 + page.lacing.size();
    for(size_t i = 0; i < page.lacing.size(); ++i) {
      const unsigned seg = page.lacing[i];
      if(seg > 0)
        current.append(file.mid(static_cast<unsigned int>(bodyPos),
                                static_cast<unsigned int>(seg)));
      bodyPos += seg;
      if(seg < 255) {
        packets.push_back(current);
        current = ByteVector();
      }
    }
  }

  // A trailing unfinished packet is reported as the final partial packet so
  // rejection fixtures can be inspected too.
  if(!current.isEmpty())
    packets.push_back(current);

  return packets;
}

// Render one Ogg page with correct lacing-derived layout and Ogg CRC.
ByteVector makePage(uint32_t serial, uint32_t seq, unsigned char type,
                    int64_t granule, const U8Vec &lacing,
                    const ByteVector &body)
{
  ByteVector page;
  page.append(ByteVector("OggS", 4));
  page.append(ByteVector(1, static_cast<char>(0)));          // version
  page.append(ByteVector(1, static_cast<char>(type)));      // header type
  putLe64(page, granule);
  putLe32(page, serial);
  putLe32(page, seq);
  page.append(ByteVector(4, 0));                             // CRC placeholder
  page.append(ByteVector(1, static_cast<char>(lacing.size())));
  for(size_t i = 0; i < lacing.size(); ++i)
    page.append(ByteVector(1, static_cast<char>(lacing[i])));
  page.append(body);

  const uint32_t crc = oggCrc(
      reinterpret_cast<const unsigned char *>(page.data()),
      static_cast<size_t>(page.size()));
  const ByteVector crcBytes = ByteVector::fromUInt(crc, false);
  std::copy(crcBytes.begin(), crcBytes.end(), page.begin() + 22);
  return page;
}

// Lacing segment sequence for a complete packet.  A size that is a multiple
// of 255 ends with a zero terminating segment.
U8Vec completeLacing(size_t size)
{
  U8Vec lacing;
  while(size >= 255) {
    lacing.push_back(255);
    size -= 255;
  }
  lacing.push_back(static_cast<unsigned char>(size));
  return lacing;
}

// Lacing for a chunk that ends a page while its packet continues; the chunk
// size must be a multiple of 255 so the table ends on a 255 segment.
U8Vec continuedLacing(size_t chunkSizeMultipleOf255)
{
  U8Vec lacing;
  while(chunkSizeMultipleOf255 > 0) {
    lacing.push_back(255);
    chunkSizeMultipleOf255 -= 255;
  }
  return lacing;
}

ByteVector pageFromPackets(uint32_t serial, uint32_t seq, unsigned char type,
                           int64_t granule,
                           const std::vector<ByteVector> &packets)
{
  U8Vec lacing;
  ByteVector body;
  for(size_t i = 0; i < packets.size(); ++i) {
    const U8Vec l = completeLacing(packets[i].size());
    lacing.insert(lacing.end(), l.begin(), l.end());
    body.append(packets[i]);
  }
  return makePage(serial, seq, type, granule, lacing, body);
}

// Hand-build a valid Vorbis comment packet (\x03vorbis + Xiph comment body).
ByteVector buildCommentPacket(const std::string &value)
{
  const std::string vendor = "Xiph.Org libVorbis I 20020717";
  const std::string field = "COMMENT=" + value;

  ByteVector packet = ByteVector("\x03vorbis", 7);
  putLe32(packet, static_cast<uint32_t>(vendor.size()));
  packet.append(bytesFromStdString(vendor));
  putLe32(packet, 1);  // one user field
  putLe32(packet, static_cast<uint32_t>(field.size()));
  packet.append(bytesFromStdString(field));
  packet.append(ByteVector(1, static_cast<char>(0x01)));  // framing bit
  return packet;
}

ByteVector opaquePayload(int seed, size_t size)
{
  ByteVector v(static_cast<unsigned int>(size), 0);
  for(size_t i = 0; i < size; ++i)
    v[static_cast<unsigned int>(i)] =
        static_cast<char>((static_cast<unsigned>(i * 31 + seed * 7 + (i >> 3))) & 0xffu);
  return v;
}

// Patch the sequence number and/or header-type flag of one page in a file
// image and recompute its CRC.  Page sizes never change.
ByteVector patchPage(const ByteVector &file, uint32_t serial, uint32_t seq,
                     int newSequence, int newType)
{
  std::vector<Page> pages;
  if(!parsePages(file, pages))
    return file;

  ByteVector out = file;
  for(size_t i = 0; i < pages.size(); ++i) {
    const Page &page = pages[i];
    if(page.serial != serial || page.seq != seq)
      continue;

    const size_t off = page.offset;
    if(newSequence >= 0) {
      ByteVector seqBytes = ByteVector::fromUInt(
          static_cast<unsigned int>(newSequence), false);
      std::copy(seqBytes.begin(), seqBytes.end(), out.begin() + off + 18);
    }
    if(newType >= 0)
      out[static_cast<unsigned int>(off + 5)] = static_cast<char>(newType);

    out[static_cast<unsigned int>(off + 22)] = 0;
    out[static_cast<unsigned int>(off + 23)] = 0;
    out[static_cast<unsigned int>(off + 24)] = 0;
    out[static_cast<unsigned int>(off + 25)] = 0;

    const uint32_t crc = oggCrc(
        reinterpret_cast<const unsigned char *>(out.data() + off),
        static_cast<size_t>(page.raw.size()));
    const ByteVector crcBytes = ByteVector::fromUInt(crc, false);
    std::copy(crcBytes.begin(), crcBytes.end(), out.begin() + off + 22);
    return out;
  }
  return out;
}

std::string testBaseDir()
{
  static std::string base;
  if(!base.empty())
    return base;

  base = ".task-build/mux-comment";
  if(::mkdir(base.c_str(), 0755) != 0 && errno != EEXIST) {
    const char *tmp = std::getenv("TMPDIR");
    base = std::string(tmp && *tmp ? tmp : "/tmp") + "/mux-comment";
    ::mkdir(base.c_str(), 0755);
  }
  return base;
}

std::string uniqueTempPath(const char *tag)
{
  static unsigned counter = 0;
  char name[256];
  std::snprintf(name, sizeof(name), "%s/%s-%ld-%u.ogg",
                testBaseDir().c_str(), tag,
                static_cast<long>(::getpid()), ++counter);
  return std::string(name);
}

bool writeBytes(const std::string &path, const ByteVector &data)
{
  std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
  if(!out)
    return false;
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  return out.good();
}

ByteVector readBytes(const std::string &path)
{
  const std::string s = readFile(path);
  return ByteVector(s.data(), static_cast<unsigned int>(s.size()));
}

}  // namespace mx

using mx::U8Vec;

// ---------------------------------------------------------------------------
// Fixture model: a rich interleaved file built from empty.ogg's real packets.
// ---------------------------------------------------------------------------

static const uint32_t SER_A = 0xA1A1A1A1u;  // second Vorbis stream (not target)
static const uint32_t SER_O = 0x0B0B0B0Bu;  // opaque bypass stream
static const uint32_t SER_T = 0x7E57E57u;    // selected target Vorbis stream
static const long long T_GRAN_END = 162496;  // empty.ogg endpoint granule @44.1kHz
static const int T_SAMPLE_RATE = 44100;
static const int T_DURATION_MS = 3685;      // round(162496*1000/44100)

enum BuiltRole {
  ROLE_FOREIGN = 0,
  ROLE_TARGET_BOS = 1,
  ROLE_TARGET_HEADER = 2,
  ROLE_TARGET_AUDIO = 3
};

struct BuiltPage {
  uint32_t serial;
  uint32_t seq;
  unsigned char type;
  long long granule;
  int role;
  ByteVector raw;
};

struct Fixture {
  ByteVector bytes;
  std::vector<BuiltPage> pages;
  ByteVector idPacket;
  ByteVector originalCommentPacket;  // long spanning comment of target
  ByteVector shortCommentPacket;      // empty.ogg's original 45-byte comment
  ByteVector setupPacket;
  std::vector<ByteVector> audioPackets;  // 161 real 1-byte audio packets
  ByteVector contAudio;                  // 500-byte packet spanning two audio pages
  std::string longCommentValue;
  long targetPageBytes;
};

enum FixtureDefect {
  DEFECT_NONE = 0,
  DEFECT_RESIDUAL_TAIL = 1,   // target EOS page ends mid-packet (lacing ends 255)
  DEFECT_HEADER_BOUNDARY = 2  // first audio byte shares the setup-end page
};

static void appendBuiltPage(Fixture &fx, uint32_t serial, uint32_t seq,
                           unsigned char type, long long granule, int role,
                           const U8Vec &lacing, const ByteVector &body)
{
  BuiltPage bp;
  bp.serial = serial;
  bp.seq = seq;
  bp.type = type;
  bp.granule = granule;
  bp.role = role;
  bp.raw = mx::makePage(serial, seq, type, granule, lacing, body);
  fx.pages.push_back(bp);
  fx.bytes.append(bp.raw);
  if(role == ROLE_TARGET_BOS || role == ROLE_TARGET_HEADER ||
     role == ROLE_TARGET_AUDIO)
    fx.targetPageBytes += static_cast<long>(bp.raw.size());
}

static ByteVector loadEmptyOggPacket(unsigned int index)
{
  const std::string path = mx::findEmptyOgg();
  const ByteVector file = mx::bytesFromStdString(mx::readFile(path));
  std::vector<mx::Page> pages;
  if(!mx::parsePages(file, pages))
    return ByteVector();
  const std::vector<ByteVector> packets =
      mx::reassemblePackets(pages, 0x3bbfdbb6u, file);
  if(index >= packets.size())
    return ByteVector();
  return packets[index];
}

// Build the workhorse interleaved fixture.  Physical page order:
//   A-BOS, O-BOS, T-BOS (all BOS clustered up front; T is the third stream),
//   then A header, O pages and T header/audio pages arbitrarily interleaved,
//   with the opaque O EOS page as the very last page (foreign tail later than
//   the target EOS).  The target comment spans three pages and its final page
//   co-locates the setup packet, which ends exactly at the page tail; the
//   target audio section contains a packet continued across two pages plus
//   the 161 real one-byte audio packets, ending at granule 162496.
static Fixture buildRichFixture(FixtureDefect defect = DEFECT_NONE)
{
  mx::initCrcTable();

  Fixture fx;
  fx.targetPageBytes = 0;
  fx.idPacket = loadEmptyOggPacket(0);
  fx.shortCommentPacket = loadEmptyOggPacket(1);
  fx.setupPacket = loadEmptyOggPacket(2);

  const ByteVector emptyFile =
      mx::bytesFromStdString(mx::readFile(mx::findEmptyOgg()));
  std::vector<mx::Page> emptyPages;
  mx::parsePages(emptyFile, emptyPages);
  const std::vector<ByteVector> emptyPackets =
      mx::reassemblePackets(emptyPages, 0x3bbfdbb6u, emptyFile);
  for(size_t i = 3; i < emptyPackets.size(); ++i)
    fx.audioPackets.push_back(emptyPackets[i]);
  assert(fx.idPacket.size() == 30);
  assert(fx.shortCommentPacket.size() == 45);
  assert(fx.setupPacket.size() == 3832);
  assert(fx.audioPackets.size() == 161);

  fx.longCommentValue = std::string(10000, 'M');
  fx.originalCommentPacket = mx::buildCommentPacket(fx.longCommentValue);
  assert(fx.originalCommentPacket.size() == 10057);

  // A continuous 500-byte "audio" packet assembled from the real 161 audio
  // bytes (cycled), used to exercise audio continuation pages.
  ByteVector realAudioBody;
  for(size_t i = 0; i < fx.audioPackets.size(); ++i)
    realAudioBody.append(fx.audioPackets[i]);
  fx.contAudio = ByteVector(500, 0);
  for(int i = 0; i < 500; ++i)
    fx.contAudio[static_cast<unsigned int>(i)] =
        realAudioBody[static_cast<unsigned int>(i % realAudioBody.size())];

  // Build the physical layout through the uniform recorder so every page is
  // available for verbatim comparison after a rewrite.
  //
  // A0: stream A BOS with the real identification packet alone.
  appendBuiltPage(fx, SER_A, 0, 0x02, 0, ROLE_FOREIGN,
                  mx::completeLacing(fx.idPacket.size()), fx.idPacket);

  // O0: opaque bypass BOS.
  appendBuiltPage(fx, SER_O, 0, 0x02, 0, ROLE_FOREIGN,
                  mx::completeLacing(20),
                  mx::bytesFromStdString("OPAQUE-BYPASS-BOS-v1"));

  // T0: target BOS with the real identification packet alone.
  appendBuiltPage(fx, SER_T, 0, 0x02, 0, ROLE_TARGET_BOS,
                  mx::completeLacing(fx.idPacket.size()), fx.idPacket);

  // A1: original short comment + setup co-page (exact empty.ogg layout).
  {
    U8Vec lacing = mx::completeLacing(fx.shortCommentPacket.size());
    const U8Vec setupLacing = mx::completeLacing(fx.setupPacket.size());
    lacing.insert(lacing.end(), setupLacing.begin(), setupLacing.end());
    ByteVector body = fx.shortCommentPacket;
    body.append(fx.setupPacket);
    appendBuiltPage(fx, SER_A, 1, 0x00, 0, ROLE_FOREIGN, lacing, body);
  }

  // O1: opaque data page.
  appendBuiltPage(fx, SER_O, 1, 0x00, 1000, ROLE_FOREIGN,
                  mx::completeLacing(300), mx::opaquePayload(11, 300));

  // T comment pages: split the long comment into 4080-byte (16*255) chunks.
  const size_t chunk = 16 * 255;
  const size_t cSize = fx.originalCommentPacket.size();
  const size_t fullChunks = cSize / chunk;
  const size_t remainder = cSize % chunk;
  assert(fullChunks == 2);
  assert(remainder == 1897);

  // TC1 (seq 1): first partial comment chunk, fresh packet, granule -1.
  appendBuiltPage(fx, SER_T, 1, 0x00, -1, ROLE_TARGET_HEADER,
                  mx::continuedLacing(chunk),
                  fx.originalCommentPacket.mid(0, static_cast<unsigned int>(chunk)));

  // O2 interleaved between target comment pages.
  appendBuiltPage(fx, SER_O, 2, 0x00, -1, ROLE_FOREIGN,
                  mx::completeLacing(5000), mx::opaquePayload(22, 5000));

  // TC2 (seq 2): continued comment chunk, CONT flag, granule -1.
  appendBuiltPage(fx, SER_T, 2, 0x01, -1, ROLE_TARGET_HEADER,
                  mx::continuedLacing(chunk),
                  fx.originalCommentPacket.mid(
                      static_cast<unsigned int>(chunk),
                      static_cast<unsigned int>(chunk)));

  // TC3 (seq 3): final comment chunk (terminated) co-located with setup,
  // which ends exactly at the page tail; granule 0.
  {
    U8Vec lacing = mx::completeLacing(remainder);
    const U8Vec setupLacing = mx::completeLacing(fx.setupPacket.size());
    lacing.insert(lacing.end(), setupLacing.begin(), setupLacing.end());
    ByteVector body = fx.originalCommentPacket.mid(
        static_cast<unsigned int>(2 * chunk),
        static_cast<unsigned int>(remainder));
    body.append(fx.setupPacket);

    if(defect == DEFECT_HEADER_BOUNDARY) {
      // Violate the header/audio boundary: append the first real audio byte
      // after setup on the same page, so setup no longer ends at page tail.
      const U8Vec audioLacing = mx::completeLacing(1);
      lacing.insert(lacing.end(), audioLacing.begin(), audioLacing.end());
      body.append(fx.audioPackets[0]);
    }

    appendBuiltPage(fx, SER_T, 3, 0x01, 0, ROLE_TARGET_HEADER, lacing, body);
  }

  // O3 interleaved after the target header region.
  appendBuiltPage(fx, SER_O, 3, 0x00, 2000, ROLE_FOREIGN,
                  mx::completeLacing(120), mx::opaquePayload(33, 120));

  // TA1 (seq 4): first 255 bytes of the spanning audio packet; page ends
  // on a 255 lacing value, granule -1, no CONT (fresh audio packet).
  appendBuiltPage(fx, SER_T, 4, 0x00, -1, ROLE_TARGET_AUDIO,
                  mx::continuedLacing(255),
                  fx.contAudio.mid(0, 255));

  // TA2 (seq 5): continuation with the final 245 bytes, CONT flag, granule
  // at the packet's completion position.
  appendBuiltPage(fx, SER_T, 5, 0x01, 8192, ROLE_TARGET_AUDIO,
                  mx::completeLacing(245),
                  fx.contAudio.mid(255, 245));

  // A2: stream A's EOS page with all 161 real one-byte audio packets.
  {
    U8Vec lacing;
    ByteVector body;
    for(size_t i = 0; i < fx.audioPackets.size(); ++i) {
      const U8Vec l = mx::completeLacing(fx.audioPackets[i].size());
      lacing.insert(lacing.end(), l.begin(), l.end());
      body.append(fx.audioPackets[i]);
    }
    appendBuiltPage(fx, SER_A, 2, 0x04, T_GRAN_END, ROLE_FOREIGN, lacing, body);
  }

  // TA3 (seq 6): first 80 real audio packets on one page.
  {
    std::vector<ByteVector> part(fx.audioPackets.begin(),
                                 fx.audioPackets.begin() + 80);
    U8Vec lacing;
    ByteVector body;
    for(size_t i = 0; i < part.size(); ++i) {
      const U8Vec l = mx::completeLacing(part[i].size());
      lacing.insert(lacing.end(), l.begin(), l.end());
      body.append(part[i]);
    }
    appendBuiltPage(fx, SER_T, 6, 0x00, 160000, ROLE_TARGET_AUDIO, lacing, body);
  }

  if(defect == DEFECT_RESIDUAL_TAIL) {
    // Malformed tail: EOS-flagged page ending on an unfinished 255 segment.
    appendBuiltPage(fx, SER_T, 7, 0x04, T_GRAN_END, ROLE_TARGET_AUDIO,
                    mx::continuedLacing(255), mx::opaquePayload(77, 255));
  }
  else {
    // TA4 (seq 7): remaining 81 real audio packets and target EOS, endpoint
    // granule taken from the real empty.ogg stream.
    std::vector<ByteVector> part(fx.audioPackets.begin() + 80,
                                 fx.audioPackets.end());
    U8Vec lacing;
    ByteVector body;
    for(size_t i = 0; i < part.size(); ++i) {
      const U8Vec l = mx::completeLacing(part[i].size());
      lacing.insert(lacing.end(), l.begin(), l.end());
      body.append(part[i]);
    }
    appendBuiltPage(fx, SER_T, 7, 0x04, T_GRAN_END, ROLE_TARGET_AUDIO,
                    lacing, body);
  }

  // O4: opaque stream EOS, deliberately the last physical page so the
  // foreign tail sits later than the target EOS.
  appendBuiltPage(fx, SER_O, 4, 0x04, 999999, ROLE_FOREIGN,
                  mx::completeLacing(77), mx::opaquePayload(44, 77));

  return fx;
}

// ---------------------------------------------------------------------------
// Independent verification of a rewritten file image.  Uses only the local
// Ogg interpreter plus TagLib's XiphComment parser on reassembled bytes.
// Returns 0 when every check passes; TASK_CHECK failures return 1.
// ---------------------------------------------------------------------------

static int verifyRewrite(const Fixture &fx, const ByteVector &out,
                         const std::string &artist,
                         const std::string &comment, bool expectMultipage)
{
  std::vector<mx::Page> pages;
  TASK_CHECK(mx::parsePages(out, pages));
  TASK_CHECK(!pages.empty());

  for(size_t i = 0; i < pages.size(); ++i)
    TASK_CHECK(pages[i].crcOk);

  // Every serial's page sequence numbers must be continuous from zero in
  // physical order.
  {
    std::map<uint32_t, unsigned int> nextSeq;
    for(size_t i = 0; i < pages.size(); ++i) {
      const uint32_t s = pages[i].serial;
      const unsigned int expected = nextSeq[s];
      TASK_CHECK(pages[i].seq == expected);
      nextSeq[s] = expected + 1;
    }
  }

  // Foreign (non-target) pages must be byte-identical to the constructed ones
  // and keep their relative physical order.
  {
    size_t foreignIndex = 0;
    for(size_t i = 0; i < pages.size(); ++i) {
      if(pages[i].serial == SER_T)
        continue;
      while(foreignIndex < fx.pages.size() &&
            fx.pages[foreignIndex].serial == SER_T)
        ++foreignIndex;
      TASK_CHECK(foreignIndex < fx.pages.size());
      const BuiltPage &expected = fx.pages[foreignIndex];
      TASK_CHECK(pages[i].serial == expected.serial);
      TASK_CHECK(pages[i].seq == expected.seq);
      TASK_CHECK(pages[i].raw == expected.raw);
      ++foreignIndex;
    }
    while(foreignIndex < fx.pages.size() &&
          fx.pages[foreignIndex].serial == SER_T)
      ++foreignIndex;
    TASK_CHECK(foreignIndex == fx.pages.size());
  }

  // The target BOS page (sequence zero) is never rewritten.
  {
    const BuiltPage *expectedBos = 0;
    for(size_t i = 0; i < fx.pages.size(); ++i) {
      if(fx.pages[i].serial == SER_T && fx.pages[i].seq == 0) {
        expectedBos = &fx.pages[i];
        break;
      }
    }
    TASK_CHECK(expectedBos != 0);

    bool found = false;
    for(size_t i = 0; i < pages.size(); ++i) {
      if(pages[i].serial == SER_T && pages[i].seq == 0) {
        TASK_CHECK(pages[i].raw == expectedBos->raw);
        found = true;
      }
    }
    TASK_CHECK(found);
  }

  // Target audio pages: paired in order with the constructed audio pages;
  // only the sequence-number and CRC fields (bytes 18..25) may differ.
  {
    std::vector<const BuiltPage *> oldAudio;
    for(size_t i = 0; i < fx.pages.size(); ++i)
      if(fx.pages[i].serial == SER_T && fx.pages[i].role == ROLE_TARGET_AUDIO)
        oldAudio.push_back(&fx.pages[i]);
    TASK_CHECK(oldAudio.size() == 4);

    std::vector<size_t> outT;
    for(size_t i = 0; i < pages.size(); ++i)
      if(pages[i].serial == SER_T)
        outT.push_back(i);
    TASK_CHECK(outT.size() > oldAudio.size());

    const size_t newHeaderCount = outT.size() - 1 - oldAudio.size();
    if(expectMultipage)
      TASK_CHECK(newHeaderCount > 2);

    for(size_t k = 0; k < oldAudio.size(); ++k) {
      const mx::Page &newPage = pages[outT[1 + newHeaderCount + k]];
      const BuiltPage &oldPage = *oldAudio[k];

      TASK_CHECK(newPage.raw.size() == oldPage.raw.size());
      TASK_CHECK(std::memcmp(newPage.raw.data(), oldPage.raw.data(), 18) == 0);
      TASK_CHECK(std::memcmp(newPage.raw.data() + 26,
                             oldPage.raw.data() + 26,
                             oldPage.raw.size() - 26) == 0);
      // The renumbered page occupies the k-th audio slot after BOS+headers.
      TASK_CHECK(newPage.seq == static_cast<uint32_t>(1 + newHeaderCount + k));
      TASK_CHECK(newPage.crcOk);
    }
  }

  // Independent packet reassembly for the target stream.
  const std::vector<ByteVector> packets =
      mx::reassemblePackets(pages, SER_T, out);
  TASK_CHECK(packets.size() == 165);  // 3 headers + 1 continued audio + 161
  TASK_CHECK(packets.size() > 0 && packets[0] == fx.idPacket);
  TASK_CHECK(packets.size() > 2 && packets[2] == fx.setupPacket);
  TASK_CHECK(packets.size() > 3 && packets[3] == fx.contAudio);
  for(size_t i = 0; i < fx.audioPackets.size(); ++i)
    TASK_CHECK(packets[4 + i] == fx.audioPackets[i]);

  // The rewritten comment must parse to the requested fields when fed through
  // TagLib's XiphComment parser on the independently reassembled packet.
  if(packets.size() > 1) {
    TASK_CHECK(packets[1].size() >= 7);
    TASK_CHECK(packets[1].mid(0, 7) == ByteVector("\x03vorbis", 7));
    Ogg::XiphComment parsed(packets[1].mid(7));
    TASK_CHECK(parsed.artist() == String(artist, String::UTF8));
    TASK_CHECK(parsed.comment() == String(comment, String::UTF8));
  }

  // All BOS pages must still precede every non-BOS page physically.
  {
    bool seenNonBos = false;
    for(size_t i = 0; i < pages.size(); ++i) {
      const bool bos = (pages[i].type & 0x02) != 0;
      if(bos)
        TASK_CHECK(!seenNonBos);
      else
        seenNonBos = true;
    }
  }

  return 0;
}

// ---------------------------------------------------------------------------
// selection group
// ---------------------------------------------------------------------------

static int case_selection_target_not_first_filename()
{
  const Fixture fx = buildRichFixture();
  const std::string path = mx::uniqueTempPath("sel-file");
  TASK_CHECK(mx::writeBytes(path, fx.bytes));

  {
    Vorbis::File f(path.c_str(), true, AudioProperties::Average, SER_T);
    TASK_CHECK(f.isValid());
    TASK_CHECK(f.tag() != 0);
    TASK_CHECK(f.audioProperties() != 0);
    TASK_CHECK(f.audioProperties()->sampleRate() == T_SAMPLE_RATE);
    TASK_CHECK(f.audioProperties()->channels() == 2);
    TASK_CHECK(f.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);

    // Average bitrate must count only the target stream's page bytes.
    const double exactLength =
        static_cast<double>(T_GRAN_END) * 1000.0 / T_SAMPLE_RATE;
    const long scopedOverhead =
        fx.targetPageBytes -
        static_cast<long>(fx.idPacket.size()) -
        static_cast<long>(fx.originalCommentPacket.size()) -
        static_cast<long>(fx.setupPacket.size());
    const int expectedBitrate =
        static_cast<int>(scopedOverhead * 8.0 / exactLength + 0.5);
    TASK_CHECK(f.audioProperties()->bitrate() == expectedBitrate);

    const long physicalOverhead =
        static_cast<long>(fx.bytes.size()) -
        static_cast<long>(fx.idPacket.size()) -
        static_cast<long>(fx.originalCommentPacket.size()) -
        static_cast<long>(fx.setupPacket.size());
    const int physicalBitrate =
        static_cast<int>(physicalOverhead * 8.0 / exactLength + 0.5);
    TASK_CHECK(physicalBitrate > expectedBitrate);
    TASK_CHECK(f.audioProperties()->bitrate() != physicalBitrate);

    // Every packet access is scoped to the selected serial.
    TASK_CHECK(f.packet(0) == fx.idPacket);
    TASK_CHECK(f.packet(2) == fx.setupPacket);
    TASK_CHECK(f.packet(3) == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(f.packet(4 + static_cast<unsigned int>(i)) == fx.audioPackets[i]);

    TASK_CHECK(f.firstPageHeader() != 0);
    TASK_CHECK(f.firstPageHeader()->streamSerialNumber() == SER_T);
    TASK_CHECK(f.firstPageHeader()->pageSequenceNumber() == 0);
    TASK_CHECK(f.firstPageHeader()->firstPageOfStream());
    TASK_CHECK(f.firstPageHeader()->absoluteGranularPosition() == 0);

    TASK_CHECK(f.lastPageHeader() != 0);
    TASK_CHECK(f.lastPageHeader()->streamSerialNumber() == SER_T);
    TASK_CHECK(f.lastPageHeader()->lastPageOfStream());
    TASK_CHECK(f.lastPageHeader()->pageSequenceNumber() == 7);
    TASK_CHECK(f.lastPageHeader()->absoluteGranularPosition() == T_GRAN_END);

    // The source comment spanned pages and shared its final page with setup.
    TASK_CHECK(f.tag()->comment() == String(fx.longCommentValue, String::UTF8));
    TASK_CHECK(f.tag()->artist().isEmpty());
  }

  // The other Vorbis stream remains independently selectable.
  {
    Vorbis::File a(path.c_str(), true, AudioProperties::Average, SER_A);
    TASK_CHECK(a.isValid());
    TASK_CHECK(a.tag() != 0);
    TASK_CHECK(a.tag()->fieldCount() == 0);
    TASK_CHECK(a.packet(0) == fx.idPacket);
    TASK_CHECK(a.packet(1) == fx.shortCommentPacket);
    TASK_CHECK(a.packet(2) == fx.setupPacket);
    TASK_CHECK(a.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
    TASK_CHECK(a.lastPageHeader()->streamSerialNumber() == SER_A);
    TASK_CHECK(a.lastPageHeader()->pageSequenceNumber() == 2);
  }

  // Independent page interpretation: the opaque stream's EOS is the physical
  // last page and lies after the target EOS.
  {
    const ByteVector disk = mx::readBytes(path);
    std::vector<mx::Page> pages;
    TASK_CHECK(mx::parsePages(disk, pages));
    TASK_CHECK(!pages.empty());
    TASK_CHECK(pages.back().serial == SER_O);
    TASK_CHECK(pages.back().seq == 4);
    TASK_CHECK((pages.back().type & 0x04) != 0);
    TASK_CHECK(pages.back().granule == 999999);

    size_t targetEosOffset = 0;
    for(size_t i = 0; i < pages.size(); ++i) {
      if(pages[i].serial == SER_T && (pages[i].type & 0x04))
        targetEosOffset = pages[i].offset;
    }
    TASK_CHECK(targetEosOffset > 0);
    TASK_CHECK(pages.back().offset > targetEosOffset);
  }

  std::remove(path.c_str());
  return 0;
}

static int case_selection_iostream_serials()
{
  const Fixture fx = buildRichFixture();
  ByteVectorStream stream(fx.bytes);

  {
    Vorbis::File t(&stream, true, AudioProperties::Average, SER_T);
    TASK_CHECK(t.isValid());
    TASK_CHECK(t.tag() != 0);
    TASK_CHECK(t.audioProperties()->sampleRate() == T_SAMPLE_RATE);
    TASK_CHECK(t.audioProperties()->channels() == 2);
    TASK_CHECK(t.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
    TASK_CHECK(t.packet(0) == fx.idPacket);
    TASK_CHECK(t.packet(2) == fx.setupPacket);
    TASK_CHECK(t.packet(3) == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(t.packet(4 + static_cast<unsigned int>(i)) == fx.audioPackets[i]);
    TASK_CHECK(t.tag()->comment() == String(fx.longCommentValue, String::UTF8));
    TASK_CHECK(t.lastPageHeader()->streamSerialNumber() == SER_T);
    TASK_CHECK(t.lastPageHeader()->absoluteGranularPosition() == T_GRAN_END);
  }

  // The opaque bypass serial has no Vorbis BOS -> invalid.
  {
    Vorbis::File o(&stream, true, AudioProperties::Average, SER_O);
    TASK_CHECK(!o.isValid());
    TASK_CHECK(o.tag() == 0);
    TASK_CHECK(o.audioProperties() == 0);
  }

  // A serial that does not exist at all -> invalid.
  {
    Vorbis::File bogus(&stream, true, AudioProperties::Average, 0x12345678u);
    TASK_CHECK(!bogus.isValid());
    TASK_CHECK(bogus.tag() == 0);
  }

  // The second Vorbis serial works through the IOStream entry as well.
  {
    Vorbis::File a(&stream, true, AudioProperties::Average, SER_A);
    TASK_CHECK(a.isValid());
    TASK_CHECK(a.packet(1) == fx.shortCommentPacket);
    TASK_CHECK(a.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
  }

  return 0;
}

static int case_selection_legacy_three_arg()
{
  const std::string source = mx::findEmptyOgg();
  const std::string path = mx::uniqueTempPath("legacy");
  TASK_CHECK(mx::writeBytes(path, mx::bytesFromStdString(mx::readFile(source))));

  {
    // The original three-argument constructor keeps the single-stream behavior.
    Vorbis::File f(path.c_str());
    TASK_CHECK(f.isValid());
    TASK_CHECK(f.audioProperties() != 0);
    TASK_CHECK(f.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
    TASK_CHECK(f.packet(0).size() == 30);
    f.tag()->setArtist(String("legacy-baseline", String::UTF8));
    TASK_CHECK(f.save());
  }
  {
    Vorbis::File g(path.c_str());
    TASK_CHECK(g.isValid());
    TASK_CHECK(g.tag()->artist() == String("legacy-baseline", String::UTF8));
    TASK_CHECK(g.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
    TASK_CHECK(g.lastPageHeader()->absoluteGranularPosition() == T_GRAN_END);
  }

  std::remove(path.c_str());
  return 0;
}

// ---------------------------------------------------------------------------
// rewrite group
// ---------------------------------------------------------------------------

static int case_rewrite_short_filename()
{
  const Fixture fx = buildRichFixture();
  const std::string path = mx::uniqueTempPath("rw-short");
  TASK_CHECK(mx::writeBytes(path, fx.bytes));

  {
    Vorbis::File f(path.c_str(), true, AudioProperties::Average, SER_T);
    TASK_CHECK(f.isValid());
    f.tag()->setArtist(String("SHORT-ARTIST", String::UTF8));
    f.tag()->setComment(String("short-comment", String::UTF8));
    TASK_CHECK(f.save());
  }

  const ByteVector out = mx::readBytes(path);
  TASK_CHECK(verifyRewrite(fx, out, "SHORT-ARTIST", "short-comment", false) == 0);

  {
    Vorbis::File g(path.c_str(), true, AudioProperties::Average, SER_T);
    TASK_CHECK(g.isValid());
    TASK_CHECK(g.tag()->artist() == String("SHORT-ARTIST", String::UTF8));
    TASK_CHECK(g.tag()->comment() == String("short-comment", String::UTF8));
    TASK_CHECK(g.audioProperties()->sampleRate() == T_SAMPLE_RATE);
    TASK_CHECK(g.audioProperties()->channels() == 2);
    TASK_CHECK(g.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
    TASK_CHECK(g.lastPageHeader()->absoluteGranularPosition() == T_GRAN_END);
    TASK_CHECK(g.packet(2) == fx.setupPacket);
    TASK_CHECK(g.packet(3) == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(g.packet(4 + static_cast<unsigned int>(i)) == fx.audioPackets[i]);
  }

  std::remove(path.c_str());
  return 0;
}

static int case_rewrite_three_saves_filename()
{
  const Fixture fx = buildRichFixture();
  const std::string path = mx::uniqueTempPath("rw-three-file");
  TASK_CHECK(mx::writeBytes(path, fx.bytes));
  const std::string big(70000, 'Z');

  // The same File object performs short -> long (>2 pages) -> short.  Reads
  // after each save go through the same handle (coherent with its stdio
  // buffer); independent byte parsing happens only after the File is closed.
  {
    Vorbis::File f(path.c_str(), true, AudioProperties::Average, SER_T);
    TASK_CHECK(f.isValid());

    // Step 1: short comment.
    f.tag()->setArtist(String("A1", String::UTF8));
    f.tag()->setComment(String("short-one", String::UTF8));
    TASK_CHECK(f.save());
    TASK_CHECK(f.tag()->artist() == String("A1", String::UTF8));
    TASK_CHECK(f.tag()->comment() == String("short-one", String::UTF8));
    TASK_CHECK(f.packet(0) == fx.idPacket);
    TASK_CHECK(f.packet(2) == fx.setupPacket);
    TASK_CHECK(f.packet(3) == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(f.packet(4 + static_cast<unsigned int>(i)) == fx.audioPackets[i]);

    // Step 2: long comment spanning more than two replacement header pages.
    f.tag()->setArtist(String("A2-LONG", String::UTF8));
    f.tag()->setComment(String(big, String::UTF8));
    TASK_CHECK(f.save());
    TASK_CHECK(f.tag()->comment() == String(big, String::UTF8));
    TASK_CHECK(f.packet(0) == fx.idPacket);
    TASK_CHECK(f.packet(2) == fx.setupPacket);
    TASK_CHECK(f.packet(3) == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(f.packet(4 + static_cast<unsigned int>(i)) == fx.audioPackets[i]);

    // Step 3: shorten again on the same File object.
    f.tag()->setArtist(String("A3", String::UTF8));
    f.tag()->setComment(String("final-short", String::UTF8));
    TASK_CHECK(f.save());
    TASK_CHECK(f.tag()->artist() == String("A3", String::UTF8));
    TASK_CHECK(f.tag()->comment() == String("final-short", String::UTF8));
    TASK_CHECK(f.packet(2) == fx.setupPacket);
    TASK_CHECK(f.packet(3) == fx.contAudio);
  }

  // The handle is closed and all writes flushed: independently parse and
  // byte-compare the final shortened image.
  TASK_CHECK(verifyRewrite(fx, mx::readBytes(path), "A3", "final-short", false) == 0);

  // Reopen the final file and check consistency end to end.
  {
    Vorbis::File g(path.c_str(), true, AudioProperties::Average, SER_T);
    TASK_CHECK(g.isValid());
    TASK_CHECK(g.tag()->artist() == String("A3", String::UTF8));
    TASK_CHECK(g.tag()->comment() == String("final-short", String::UTF8));
    TASK_CHECK(g.audioProperties()->sampleRate() == T_SAMPLE_RATE);
    TASK_CHECK(g.audioProperties()->channels() == 2);
    TASK_CHECK(g.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
    TASK_CHECK(g.lastPageHeader()->streamSerialNumber() == SER_T);
    TASK_CHECK(g.lastPageHeader()->absoluteGranularPosition() == T_GRAN_END);
    TASK_CHECK(g.lastPageHeader()->pageSequenceNumber() == 5);  // BOS + 1 header + 4 audio
    TASK_CHECK(g.packet(0) == fx.idPacket);
    TASK_CHECK(g.packet(2) == fx.setupPacket);
    TASK_CHECK(g.packet(3) == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(g.packet(4 + static_cast<unsigned int>(i)) == fx.audioPackets[i]);
  }

  std::remove(path.c_str());
  return 0;
}

// Filename entry with a long comment that produces more than two replacement
// header pages; the saving File is closed before the independent byte audit.
static int case_rewrite_long_filename_scoped()
{
  const Fixture fx = buildRichFixture();
  const std::string path = mx::uniqueTempPath("rw-long-file");
  TASK_CHECK(mx::writeBytes(path, fx.bytes));
  const std::string big(70000, 'Z');

  {
    Vorbis::File f(path.c_str(), true, AudioProperties::Average, SER_T);
    TASK_CHECK(f.isValid());
    f.tag()->setArtist(String("LONG-FILE", String::UTF8));
    f.tag()->setComment(String(big, String::UTF8));
    TASK_CHECK(f.save());
  }

  const ByteVector out = mx::readBytes(path);
  TASK_CHECK(verifyRewrite(fx, out, "LONG-FILE", big, true) == 0);

  {
    Vorbis::File g(path.c_str(), true, AudioProperties::Average, SER_T);
    TASK_CHECK(g.isValid());
    TASK_CHECK(g.tag()->comment() == String(big, String::UTF8));
    TASK_CHECK(g.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
    TASK_CHECK(g.lastPageHeader()->absoluteGranularPosition() == T_GRAN_END);
    TASK_CHECK(g.packet(2) == fx.setupPacket);
    TASK_CHECK(g.packet(3) == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(g.packet(4 + static_cast<unsigned int>(i)) == fx.audioPackets[i]);
  }

  std::remove(path.c_str());
  return 0;
}

static int case_rewrite_three_saves_iostream()
{
  const Fixture fx = buildRichFixture();
  ByteVectorStream stream(fx.bytes);
  const std::string big(90000, 'Q');

  {
    Vorbis::File f(&stream, true, AudioProperties::Average, SER_T);
    TASK_CHECK(f.isValid());

    f.tag()->setArtist(String("IO", String::UTF8));
    f.tag()->setComment(String("io-short", String::UTF8));
    TASK_CHECK(f.save());
    TASK_CHECK(verifyRewrite(fx, *stream.data(), "IO", "io-short", false) == 0);

    f.tag()->setComment(String(big, String::UTF8));
    TASK_CHECK(f.save());
    TASK_CHECK(verifyRewrite(fx, *stream.data(), "IO", big, true) == 0);

    f.tag()->setComment(String("io-final", String::UTF8));
    TASK_CHECK(f.save());
    TASK_CHECK(verifyRewrite(fx, *stream.data(), "IO", "io-final", false) == 0);
    TASK_CHECK(f.packet(2) == fx.setupPacket);
    TASK_CHECK(f.packet(3) == fx.contAudio);
  }

  // Reopen the mutated in-memory stream with the same serial entry point.
  {
    Vorbis::File g(&stream, true, AudioProperties::Average, SER_T);
    TASK_CHECK(g.isValid());
    TASK_CHECK(g.tag()->artist() == String("IO", String::UTF8));
    TASK_CHECK(g.tag()->comment() == String("io-final", String::UTF8));
    TASK_CHECK(g.audioProperties()->lengthInMilliseconds() == T_DURATION_MS);
    TASK_CHECK(g.lastPageHeader()->absoluteGranularPosition() == T_GRAN_END);
    TASK_CHECK(g.packet(2) == fx.setupPacket);
    TASK_CHECK(g.packet(3) == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(g.packet(4 + static_cast<unsigned int>(i)) == fx.audioPackets[i]);
  }

  return 0;
}

// ---------------------------------------------------------------------------
// boundaries group
// ---------------------------------------------------------------------------

static int case_boundary_comment_lengths()
{
  // Comment text lengths chosen so the rendered comment packet crosses exact
  // 255 lacing multiples and the 65025-byte per-page body limit.  With the
  // fixed vendor (29 bytes) and one COMMENT field the packet size is N + 57.
  const size_t lengths[] = { 0, 198, 248, 453, 65223, 70000, 130000 };

  for(size_t li = 0; li < sizeof(lengths) / sizeof(lengths[0]); ++li) {
    const size_t n = lengths[li];
    const Fixture fx = buildRichFixture();
    ByteVectorStream stream(fx.bytes);

    {
      Vorbis::File f(&stream, true, AudioProperties::Average, SER_T);
      TASK_CHECK(f.isValid());
      const std::string value(n, 'B');
      f.tag()->setComment(String(value, String::UTF8));
      TASK_CHECK(f.save());
    }

    const ByteVector &out = *stream.data();
    std::vector<mx::Page> pages;
    TASK_CHECK(mx::parsePages(out, pages));
    for(size_t i = 0; i < pages.size(); ++i)
      TASK_CHECK(pages[i].crcOk);

    const std::vector<ByteVector> packets =
        mx::reassemblePackets(pages, SER_T, out);
    TASK_CHECK(packets.size() == 165);
    TASK_CHECK(packets[0] == fx.idPacket);
    TASK_CHECK(packets[2] == fx.setupPacket);
    TASK_CHECK(packets[3] == fx.contAudio);
    for(size_t i = 0; i < fx.audioPackets.size(); ++i)
      TASK_CHECK(packets[4 + i] == fx.audioPackets[i]);

    // The independently reassembled comment packet must parse back to the
    // exact requested value, including every 255/65025 boundary.
    if(packets.size() > 1) {
      Ogg::XiphComment parsed(packets[1].mid(7));
      const std::string expected(n, 'B');
      TASK_CHECK(parsed.comment() == String(expected, String::UTF8));
    }

    // Full preservation verification; the very long comments force more than
    // two replacement header pages.
    const std::string value(n, 'B');
    TASK_CHECK(verifyRewrite(fx, out, "", value, n >= 65223) == 0);
  }

  return 0;
}

static const mx::Page *findTargetPage(const std::vector<mx::Page> &pages,
                                      uint32_t seq)
{
  for(size_t i = 0; i < pages.size(); ++i) {
    if(pages[i].serial == SER_T && pages[i].seq == seq)
      return &pages[i];
  }
  return 0;
}

static int case_boundary_input_layout_interpretation()
{
  const Fixture fx = buildRichFixture();

  std::vector<mx::Page> pages;
  TASK_CHECK(mx::parsePages(fx.bytes, pages));
  for(size_t i = 0; i < pages.size(); ++i)
    TASK_CHECK(pages[i].crcOk);

  // Target header pages carry the expected lacing/flags/granule layout.
  const mx::Page *p1 = findTargetPage(pages, 1);
  const mx::Page *p2 = findTargetPage(pages, 2);
  const mx::Page *p3 = findTargetPage(pages, 3);
  TASK_CHECK(p1 != 0 && p2 != 0 && p3 != 0);
  if(p1 && p2 && p3) {
    TASK_CHECK(p1->type == 0x00);
    TASK_CHECK(p1->granule == -1);
    TASK_CHECK(p1->lacing == mx::continuedLacing(4080));

    TASK_CHECK((p2->type & 0x01) != 0);
    TASK_CHECK(p2->granule == -1);
    TASK_CHECK(p2->lacing == mx::continuedLacing(4080));

    // seq3: 8 lacing entries for the final comment chunk (7*255 + 112)
    // followed by the 16-entry setup table (15*255 + 7); setup ends at the
    // page tail.
    TASK_CHECK((p3->type & 0x01) != 0);
    TASK_CHECK(p3->granule == 0);
    TASK_CHECK(p3->lacing.size() == 24);
    TASK_CHECK(p3->lacing[7] == 112);
    const U8Vec setupTail(p3->lacing.end() - 16, p3->lacing.end());
    TASK_CHECK(setupTail == mx::completeLacing(fx.setupPacket.size()));
    TASK_CHECK(p3->lacing.back() == 7);
  }

  // Audio continuation pair and the real packet pages.
  const mx::Page *a1 = findTargetPage(pages, 4);
  const mx::Page *a2 = findTargetPage(pages, 5);
  const mx::Page *a3 = findTargetPage(pages, 6);
  const mx::Page *a4 = findTargetPage(pages, 7);
  TASK_CHECK(a1 && a2 && a3 && a4);
  if(a1 && a2 && a3 && a4) {
    TASK_CHECK(a1->lacing.size() == 1 && a1->lacing[0] == 255);
    TASK_CHECK(a1->type == 0x00);
    TASK_CHECK(a1->granule == -1);

    TASK_CHECK(a2->lacing.size() == 1 && a2->lacing[0] == 245);
    TASK_CHECK((a2->type & 0x01) != 0);
    TASK_CHECK(a2->granule == 8192);

    TASK_CHECK(a3->lacing.size() == 80);
    for(size_t i = 0; i < a3->lacing.size(); ++i)
      TASK_CHECK(a3->lacing[i] == 1);

    TASK_CHECK((a4->type & 0x04) != 0);
    TASK_CHECK(a4->granule == T_GRAN_END);
    TASK_CHECK(a4->lacing.size() == 81);
    for(size_t i = 0; i < a4->lacing.size(); ++i)
      TASK_CHECK(a4->lacing[i] == 1);
  }

  // All BOS pages are clustered before every non-BOS page.
  for(size_t i = 0; i < pages.size(); ++i) {
    const bool bos = (pages[i].type & 0x02) != 0;
    if(i < 3)
      TASK_CHECK(bos);
    else
      TASK_CHECK(!bos);
  }
  TASK_CHECK(pages.back().serial == SER_O);

  // Independent packet sequence reads the spanned comment correctly.
  const std::vector<ByteVector> packets =
      mx::reassemblePackets(pages, SER_T, fx.bytes);
  TASK_CHECK(packets.size() == 165);
  Ogg::XiphComment parsed(packets[1].mid(7));
  TASK_CHECK(parsed.comment() == String(fx.longCommentValue, String::UTF8));

  // The tricky but valid input layout is accepted and rewritten.
  const std::string path = mx::uniqueTempPath("bound-layout");
  TASK_CHECK(mx::writeBytes(path, fx.bytes));
  {
    Vorbis::File f(path.c_str(), true, AudioProperties::Average, SER_T);
    TASK_CHECK(f.isValid());
    f.tag()->setArtist(String("BOUND", String::UTF8));
    f.tag()->setComment(String("bound-ok", String::UTF8));
    TASK_CHECK(f.save());
  }
  TASK_CHECK(verifyRewrite(fx, mx::readBytes(path), "BOUND", "bound-ok", false) == 0);
  std::remove(path.c_str());

  return 0;
}

static int runRejectionChecks(bool useFileName)
{
  struct Variant {
    std::string name;
    ByteVector bytes;
  };
  std::vector<Variant> variants;

  {
    const Fixture fx = buildRichFixture();
    // Sequence gap: target page seq 6 renumbered to 9 with a valid CRC.
    variants.push_back(Variant());
    variants.back().name = "sequence-gap";
    variants.back().bytes = mx::patchPage(fx.bytes, SER_T, 6, 9, -1);
  }
  {
    const Fixture fx = buildRichFixture();
    // Continuation contradiction: the continued audio page (seq 5) has its
    // CONT flag cleared while the previous page still ends unfinished.
    variants.push_back(Variant());
    variants.back().name = "continuation-contradiction";
    variants.back().bytes = mx::patchPage(fx.bytes, SER_T, 5, -1, 0x00);
  }
  {
    const Fixture fx = buildRichFixture();
    // Missing EOS flag on the target's final page.
    variants.push_back(Variant());
    variants.back().name = "missing-eos";
    variants.back().bytes = mx::patchPage(fx.bytes, SER_T, 7, -1, 0x00);
  }
  {
    const Fixture fx = buildRichFixture(DEFECT_RESIDUAL_TAIL);
    variants.push_back(Variant());
    variants.back().name = "residual-packet";
    variants.back().bytes = fx.bytes;
  }
  {
    const Fixture fx = buildRichFixture(DEFECT_HEADER_BOUNDARY);
    variants.push_back(Variant());
    variants.back().name = "header-audio-boundary";
    variants.back().bytes = fx.bytes;
  }

  for(size_t vi = 0; vi < variants.size(); ++vi) {
    const Variant &v = variants[vi];

    if(useFileName) {
      const std::string path =
          mx::uniqueTempPath(("rej-" + v.name).c_str());
      TASK_CHECK(mx::writeBytes(path, v.bytes));
      TASK_CHECK(mx::readBytes(path) == v.bytes);

      bool saveResult = true;
      {
        Vorbis::File f(path.c_str(), true, AudioProperties::Average, SER_T);
        TASK_CHECK(f.isValid());
        f.tag()->setArtist(String("SHOULD-NOT-SAVE", String::UTF8));
        saveResult = f.save();
      }
      TASK_CHECK(!saveResult);
      TASK_CHECK(mx::readBytes(path) == v.bytes);
      std::remove(path.c_str());
    }
    else {
      ByteVectorStream stream(v.bytes);
      {
        Vorbis::File f(&stream, true, AudioProperties::Average, SER_T);
        TASK_CHECK(f.isValid());
        f.tag()->setArtist(String("SHOULD-NOT-SAVE", String::UTF8));
        TASK_CHECK(!f.save());
      }
      TASK_CHECK(*stream.data() == v.bytes);
    }
  }

  return 0;
}

static int case_boundary_reject_filename()
{
  return runRejectionChecks(true);
}

static int case_boundary_reject_iostream()
{
  return runRejectionChecks(false);
}

// __TABLE_ENTRIES__

const struct task_case task_cases[] = {
    { "selection", "target_not_first_filename", case_selection_target_not_first_filename },
    { "selection", "iostream_serial_selection", case_selection_iostream_serials },
    { "selection", "legacy_three_arg_single_stream", case_selection_legacy_three_arg },
    { "rewrite", "short_comment_filename_preserves_pages", case_rewrite_short_filename },
    { "rewrite", "three_consecutive_saves_filename", case_rewrite_three_saves_filename },
    { "rewrite", "long_comment_filename_scoped", case_rewrite_long_filename_scoped },
    { "rewrite", "three_consecutive_saves_iostream", case_rewrite_three_saves_iostream },
    { "boundaries", "comment_lacing_lengths_and_crc", case_boundary_comment_lengths },
    { "boundaries", "input_layout_co_page_and_audio_continuation", case_boundary_input_layout_interpretation },
    { "boundaries", "reject_structural_defects_filename", case_boundary_reject_filename },
    { "boundaries", "reject_structural_defects_iostream", case_boundary_reject_iostream }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
