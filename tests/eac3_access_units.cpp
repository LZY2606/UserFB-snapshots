/*****************************************************************
|
|   tests/eac3_access_units.cpp
|
|   Task regression tests for the Bento4 E-AC-3 access-unit chain:
|     - AP4_Eac3AccessUnitParser assembly / grouping / boundaries
|     - AP4_Dec3Atom aggregated multi-entry descriptions
|     - examples/eac3_pack.cpp end-to-end MP4 production
|     - the real mp4mux binary on an oversized (>32767 byte) unit
|
|   The synthetic headers are built with a small MSB-first bit writer
|   and carry marked payloads; they are framing/BSI fixtures, not
|   playable audio. task_support/normal.ec3 is the real encoded fixture.
|
|   This file provides task_cases/task_case_count and no main(); the
|   task_support/driver.c driver supplies main().
|
****************************************************************/

#include "task_support/check.h"

#include "Ap4.h"
#include "Ap4Eac3AccessUnitParser.h"

#include <vector>
#include <string>
#include <utility>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern int eac3_pack_example(const char* input, const char* output);

/*----------------------------------------------------------------------
|   tiny MSB-first bit writer (test oracle for header bitfields)
+---------------------------------------------------------------------*/
struct TaskBitWriter {
    std::vector<AP4_UI08> m_bytes;
    unsigned int          m_bit_count;

    TaskBitWriter() : m_bit_count(0) {}

    unsigned int BitCount() const { return m_bit_count; }

    void Write(unsigned int value, unsigned int bit_count) {
        for (unsigned int i = bit_count; i > 0; --i) {
            unsigned int bit = (value >> (i - 1)) & 0x1u;
            unsigned int byte_pos = m_bit_count >> 3;
            if (byte_pos >= m_bytes.size()) m_bytes.push_back(0);
            if (bit) {
                m_bytes[byte_pos] |= (AP4_UI08)(1u << (7 - (m_bit_count & 7)));
            }
            ++m_bit_count;
        }
    }

    void WriteBytes(const AP4_UI08* data, unsigned int size) {
        for (unsigned int i = 0; i < size; ++i) Write(data[i], 8);
    }

    std::vector<AP4_UI08> Take() {
        while (m_bit_count & 7) Write(0, 1);
        m_bytes.resize((m_bit_count + 7) / 8);
        return m_bytes;
    }
};

/*----------------------------------------------------------------------
|   synthetic E-AC-3 sync frame specification / builder
+---------------------------------------------------------------------*/
struct FrameSpec {
    unsigned int strmtyp       = 0;   /* 0 independent, 1 dependent */
    unsigned int subid         = 0;   /* substream id (0..7) */
    unsigned int fscod         = 0;   /* 0=48k 1=44.1k 2=32k (3 rejected) */
    unsigned int numblk       = 3;   /* numblkscod: 0->1 1->2 2->3 3->6 blocks */
    unsigned int acmod         = 2;
    unsigned int lfeon         = 0;
    unsigned int bsid          = 16;
    unsigned int bsmod         = 0;
    unsigned int chanmap       = 0;   /* explicit 16-bit chanmap for dependent */
    bool         infomdate     = false;
    bool         addbsie       = false;
    unsigned int addbsil      = 0;   /* 0..63 -> (addbsil+1) addbsi bytes */
    std::vector<AP4_UI08> addbsi;
    unsigned int target_size   = 0;   /* force exact frame size (even); 0 = auto */
    bool         little_endian = false;
    unsigned int marker_tag    = 0;   /* marker embedded in the payload area */
};

static void
WriteBsiTail(TaskBitWriter& w, const FrameSpec& s)
{
    w.Write(s.fscod, 2);
    if (s.fscod < 3) w.Write(s.numblk, 2);
    w.Write(s.acmod, 3);
    w.Write(s.lfeon, 1);
    w.Write(s.bsid, 5);

    w.Write(0, 5);                 /* dialnorm */
    w.Write(0, 1);                 /* compre = 0 */
    if (s.acmod == 0) {
        w.Write(0, 5);             /* dialnorm2 */
        w.Write(0, 1);             /* compr2e = 0 */
    }

    if (s.strmtyp == 1) {
        w.Write(1, 1);             /* chanmape = 1 (explicit chanmap) */
        w.Write(s.chanmap, 16);
    }

    w.Write(0, 1);                 /* mixmdate = 0 (no mixing metadata) */

    w.Write(s.infomdate ? 1 : 0, 1); /* infomdate */
    if (s.infomdate) {
        w.Write(s.bsmod, 3);
        w.Write(0, 1);             /* copyrightb */
        w.Write(0, 1);             /* origbs */
        if (s.acmod == 2) w.Write(0, 4); /* dsurmod + dheadphonmod */
        if (s.acmod >= 6) w.Write(0, 2); /* dsurexmod */
        w.Write(0, 1);             /* audprodie = 0 */
        if (s.acmod == 0) w.Write(0, 1); /* audprodi2e = 0 */
        if (s.fscod < 3) w.Write(0, 1);  /* sourcefscod */
    }

    if (s.strmtyp == 0 && s.numblk != 3 && s.fscod < 3) {
        w.Write(0, 1);             /* convsync */
    }

    w.Write(s.addbsie ? 1 : 0, 1); /* addbsie */
    if (s.addbsie) {
        w.Write(s.addbsil & 0x3F, 6);
        for (size_t i = 0; i < s.addbsi.size(); ++i) {
            w.Write(s.addbsi[i], 8);
        }
    }
}

/* Build one complete sync frame. The frmsiz field is patched after the
   total length is known; the result is big-endian unless little_endian
   asks for whole-word swapping. */
static std::vector<AP4_UI08>
BuildFrame(const FrameSpec& s)
{
    TaskBitWriter w;
    w.Write(0x0B77, 16);           /* sync word (big-endian logical) */
    w.Write(s.strmtyp, 2);
    w.Write(s.subid, 3);
    w.Write(0, 11);                /* frmsiz placeholder (bits 21..31) */
    WriteBsiTail(w, s);

    std::vector<AP4_UI08> frame = w.Take();

    /* marked payload: a tag plus a deterministic pattern */
    AP4_UI08 marker[8] = { 'E', 'A', 'U', (AP4_UI08)(s.marker_tag & 0xFF),
                           (AP4_UI08)(s.marker_tag >> 8), 0x5A, 0xA5, 0x3C };
    frame.insert(frame.end(), marker, marker + sizeof(marker));
    for (unsigned int i = 0; i < 40; ++i) {
        frame.push_back((AP4_UI08)(0x40 + ((s.marker_tag + i) & 0x3F)));
    }

    if (s.target_size != 0) {
        if (frame.size() > s.target_size) {
            frame.resize(s.target_size); /* truncated-header corruption fixture */
        } else {
            while (frame.size() < s.target_size) frame.push_back(0);
        }
    }
    if (frame.size() & 1) frame.push_back(0);

    unsigned int frame_size = (unsigned int)frame.size();
    unsigned int frmsiz = frame_size / 2 - 1;
    /* patch the 11-bit frmsiz field: low 3 bits of byte[2] + byte[3] */
    frame[2] = (AP4_UI08)((frame[2] & 0xF8) | ((frmsiz >> 8) & 0x07));
    frame[3] = (AP4_UI08)(frmsiz & 0xFF);

    if (s.little_endian) {
        for (unsigned int i = 0; i + 1 < frame.size(); i += 2) {
            std::swap(frame[i], frame[i + 1]);
        }
    }
    return frame;
}

static std::vector<AP4_UI08>
ConcatFrames(const std::vector<std::vector<AP4_UI08> >& frames)
{
    std::vector<AP4_UI08> out;
    size_t total = 0;
    for (size_t i = 0; i < frames.size(); ++i) total += frames[i].size();
    out.reserve(total);
    for (size_t i = 0; i < frames.size(); ++i) {
        out.insert(out.end(), frames[i].begin(), frames[i].end());
    }
    return out;
}

/*----------------------------------------------------------------------
|   file helpers
+---------------------------------------------------------------------*/
static const char*
TestDir()
{
    return ".task-build/eac3-tests";
}

static void
EnsureTestDir()
{
    mkdir(".task-build", 0755);
    mkdir(TestDir(), 0755);
}

static bool
WriteFile(const char* path, const std::vector<AP4_UI08>& data)
{
    FILE* f = fopen(path, "wb");
    if (f == NULL) return false;
    size_t written = data.empty() ? 0 : fwrite(data.data(), 1, data.size(), f);
    int rc = fclose(f);
    return rc == 0 && written == data.size();
}

static bool
ReadFile(const char* path, std::vector<AP4_UI08>& data)
{
    FILE* f = fopen(path, "rb");
    if (f == NULL) return false;
    data.clear();
    int c;
    while ((c = fgetc(f)) != EOF) data.push_back((AP4_UI08)c);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

/*----------------------------------------------------------------------
|   parser collection helper
+---------------------------------------------------------------------*/
struct TEntry {
    unsigned int fscod, bsid, bsmod, acmod, lfeon;
    unsigned int num_dep_sub, chan_loc;
};

static TEntry
ToEntry(const AP4_Dec3Atom::SubStream& s)
{
    TEntry e;
    e.fscod = s.fscod; e.bsid = s.bsid; e.bsmod = s.bsmod;
    e.acmod = s.acmod; e.lfeon = s.lfeon;
    e.num_dep_sub = s.num_dep_sub; e.chan_loc = s.chan_loc;
    return e;
}

struct CollectSink {
    std::vector<std::vector<AP4_UI08> > units;
    std::vector<std::vector<TEntry> >  topo;
    std::vector<AP4_UI32>              rates;

    void OnUnit(const AP4_Eac3AccessUnit& u) {
        units.push_back(std::vector<AP4_UI08>(u.m_Data.GetData(),
                                               u.m_Data.GetData() + u.m_Data.GetDataSize()));
        std::vector<TEntry> t;
        for (unsigned int i = 0; i < u.m_SubStreams.ItemCount(); ++i) {
            t.push_back(ToEntry(u.m_SubStreams[i]));
        }
        topo.push_back(t);
        rates.push_back(u.m_SampleRate);
    }
};

static int
PumpUntilBlocked(AP4_Eac3AccessUnitParser& parser,
                 AP4_Eac3AccessUnit& unit,
                 CollectSink& sink)
{
    for (;;) {
        AP4_Result r = parser.FindAccessUnit(unit);
        if (r == AP4_SUCCESS) {
            sink.OnUnit(unit);
            continue;
        }
        return (int)r;
    }
}

/* Feed the whole stream (or one byte at a time with pumping after each
   byte), signal EOS and drain. Returns the terminal FindAccessUnit code. */
static int
RunCollect(const std::vector<AP4_UI08>& stream, bool byte_feed, CollectSink& sink)
{
    AP4_Eac3AccessUnitParser parser;
    AP4_Eac3AccessUnit       unit;

    if (!byte_feed) {
        AP4_Size n = (AP4_Size)stream.size();
        AP4_Result fr = parser.Feed(stream.empty() ? NULL : stream.data(), &n, 0);
        if (AP4_FAILED(fr)) return (int)fr;
    } else {
        for (size_t i = 0; i < stream.size(); ++i) {
            AP4_Size n = 1;
            AP4_Result fr = parser.Feed(&stream[i], &n, 0);
            if (AP4_FAILED(fr)) return (int)fr;
            int r = PumpUntilBlocked(parser, unit, sink);
            if (r != AP4_ERROR_NOT_ENOUGH_DATA) return r;
        }
    }

    parser.Feed(NULL, NULL, AP4_BITSTREAM_FLAG_EOS);
    return PumpUntilBlocked(parser, unit, sink);
}

/* Independently encode the expected dec3 payload bits. */
static std::vector<AP4_UI08>
ExpectedDec3Raw(AP4_UI32 data_rate, const std::vector<TEntry>& entries)
{
    TaskBitWriter w;
    w.Write(data_rate, 13);
    w.Write((unsigned int)entries.size() - 1, 3); /* num_ind_sub = count-1 */
    for (size_t i = 0; i < entries.size(); ++i) {
        const TEntry& e = entries[i];
        w.Write(e.fscod, 2);
        w.Write(e.bsid, 5);
        w.Write(0, 1);                 /* reserved */
        w.Write(0, 1);                 /* asvc */
        w.Write(e.bsmod, 3);
        w.Write(e.acmod, 3);
        w.Write(e.lfeon, 1);
        w.Write(0, 3);                 /* reserved */
        w.Write(e.num_dep_sub, 4);
        if (e.num_dep_sub > 0) w.Write(e.chan_loc, 9);
        else                  w.Write(0, 1);
    }
    return w.Take();
}

/*----------------------------------------------------------------------
|   MP4 reopen helper
+---------------------------------------------------------------------*/
struct OpenedMp4 {
    AP4_ByteStream*    bs;
    AP4_File*           file;
    AP4_Track*          track;
    AP4_Dec3Atom*       dec3;

    OpenedMp4() : bs(NULL), file(NULL), track(NULL), dec3(NULL) {}
    ~OpenedMp4() {
        delete file;
        if (bs) bs->Release();
    }
};

static bool
OpenEc3Mp4(const char* path, OpenedMp4& mp4)
{
    if (AP4_FAILED(AP4_FileByteStream::Create(path,
                                               AP4_FileByteStream::STREAM_MODE_READ,
                                               mp4.bs))) {
        return false;
    }
    mp4.file = new AP4_File(*mp4.bs);
    AP4_Movie* movie = mp4.file->GetMovie();
    if (movie == NULL) return false;
    mp4.track = movie->GetTrack(AP4_Track::TYPE_AUDIO);
    if (mp4.track == NULL) return false;
    AP4_SampleDescription* sd = mp4.track->GetSampleDescription(0);
    if (sd == NULL || sd->GetFormat() != AP4_SAMPLE_FORMAT_EC_3) return false;
    mp4.dec3 = AP4_DYNAMIC_CAST(AP4_Dec3Atom,
                                 sd->GetDetails().GetChild(AP4_ATOM_TYPE_DEC3));
    return mp4.dec3 != NULL;
}

static bool
CheckMp4Samples(AP4_Track* track, const std::vector<std::vector<AP4_UI08> >& expected)
{
    if (track->GetSampleCount() != expected.size()) return false;
    for (unsigned int i = 0; i < expected.size(); ++i) {
        AP4_Sample     sample;
        AP4_DataBuffer data;
        if (track->ReadSample(i, sample, data) != AP4_SUCCESS) return false;
        if (sample.GetDuration() != 1536) return false;
        if (data.GetDataSize() != expected[i].size()) return false;
        if (expected[i].size() &&
            memcmp(data.GetData(), expected[i].data(), expected[i].size()) != 0) {
            return false;
        }
    }
    return true;
}

/*======================================================================
|   GROUP: Assembly
+=====================================================================*/

/* 1/2/3/6 blocks per frame -> 6/3/2/1 time groups per unit, single I0 */
static int
Case_Assembly_Blocks1236(void)
{
    struct Scenario {
        unsigned int numblk;    /* numblkscod */
        unsigned int blocks;    /* blocks per frame */
        unsigned int groups;    /* frames per unit */
        unsigned int fscod;
        AP4_UI32     rate;
        unsigned int frame_size;
    };
    const Scenario scenarios[] = {
        { 3, 6, 1, 0, 48000, 768 },
        { 2, 3, 2, 0, 48000, 512 },
        { 1, 2, 3, 0, 48000, 512 },
        { 0, 1, 6, 0, 48000, 256 },
        { 3, 6, 1, 1, 44100, 768 },
        { 0, 1, 6, 2, 32000, 256 },
    };

    for (unsigned int s = 0; s < sizeof(scenarios) / sizeof(scenarios[0]); ++s) {
        const Scenario& sc = scenarios[s];
        std::vector<std::vector<AP4_UI08> > frames;
        for (unsigned int g = 0; g < sc.groups; ++g) {
            FrameSpec spec;
            spec.strmtyp = 0;
            spec.subid = 0;
            spec.fscod = sc.fscod;
            spec.numblk = sc.numblk;
            spec.acmod = 2;
            spec.lfeon = 0;
            spec.bsid = 16;
            spec.target_size = sc.frame_size;
            spec.marker_tag = 1000 + s * 100 + g;
            frames.push_back(BuildFrame(spec));
        }
        std::vector<AP4_UI08> stream = ConcatFrames(frames);
        std::vector<AP4_UI08> expected = stream;

        CollectSink sink;
        int end = RunCollect(stream, false, sink);
        TASK_CHECK(end == AP4_ERROR_EOS);
        TASK_CHECK(sink.units.size() == 1);
        TASK_CHECK(sink.rates[0] == sc.rate);

        TASK_CHECK(sink.units[0].size() == expected.size());
        TASK_CHECK(memcmp(sink.units[0].data(), expected.data(), expected.size()) == 0);

        TASK_CHECK(sink.topo[0].size() == 1);
        const TEntry& e = sink.topo[0][0];
        TASK_CHECK(e.fscod == sc.fscod);
        TASK_CHECK(e.bsid == 16);
        TASK_CHECK(e.acmod == 2);
        TASK_CHECK(e.lfeon == 0);
        TASK_CHECK(e.num_dep_sub == 0);
        TASK_CHECK(e.chan_loc == 0);

        /* the six-block accounting: groups * blocks per frame == 6 */
        TASK_CHECK(sc.groups * sc.blocks == 6);
    }
    return 0;
}

/* Two independent programs, each with several related substreams,
   overlapping chanmap bits, last program carrying related streams,
   44.1 kHz / 3 blocks per frame -> two time groups per unit. */
static int
Case_Assembly_MultiPrograms(void)
{
    /* slot template for one time group, in wire order */
    struct Slot { FrameSpec spec; unsigned int expected_loc; };
    std::vector<Slot> group;

    FrameSpec i0;
    i0.strmtyp = 0; i0.subid = 0; i0.fscod = 1; i0.numblk = 2;
    i0.acmod = 2; i0.lfeon = 0; i0.bsmod = 1; i0.infomdate = true;
    i0.target_size = 320; i0.marker_tag = 1;
    group.push_back({ i0, 0 });

    FrameSpec d00;
    d00.strmtyp = 1; d00.subid = 0; d00.fscod = 1; d00.numblk = 2;
    d00.acmod = 2; d00.chanmap = 0x0200;            /* Lrs/Rrs */
    d00.target_size = 256; d00.marker_tag = 2;
    group.push_back({ d00, 0x2 });

    FrameSpec d01;
    d01.strmtyp = 1; d01.subid = 1; d01.fscod = 1; d01.numblk = 2;
    d01.acmod = 2; d01.chanmap = 0x0600;            /* Lc/Rc | Lrs/Rrs (overlap) */
    d01.target_size = 256; d01.marker_tag = 3;
    group.push_back({ d01, 0x3 });

    FrameSpec i1;
    i1.strmtyp = 0; i1.subid = 1; i1.fscod = 1; i1.numblk = 2;
    i1.acmod = 7; i1.lfeon = 1; i1.bsmod = 3; i1.infomdate = true;
    i1.target_size = 384; i1.marker_tag = 4;
    group.push_back({ i1, 0 });

    FrameSpec d10;
    d10.strmtyp = 1; d10.subid = 0; d10.fscod = 1; d10.numblk = 2;
    d10.acmod = 7; d10.lfeon = 1; d10.chanmap = 0x0100; /* Cs */
    d10.target_size = 256; d10.marker_tag = 5;
    group.push_back({ d10, 0x4 });

    FrameSpec d11;
    d11.strmtyp = 1; d11.subid = 1; d11.fscod = 1; d11.numblk = 2;
    d11.acmod = 7; d11.lfeon = 1; d11.chanmap = 0x0080; /* Ts */
    d11.target_size = 256; d11.marker_tag = 6;
    group.push_back({ d11, 0x8 });

    FrameSpec d12;
    d12.strmtyp = 1; d12.subid = 2; d12.fscod = 1; d12.numblk = 2;
    d12.acmod = 7; d12.lfeon = 1; d12.chanmap = 0x0102; /* Cs | LFE2 (Cs overlaps d10) */
    d12.target_size = 256; d12.marker_tag = 7;
    group.push_back({ d12, 0x10C });

    const unsigned int groups_per_unit = 2; /* 3 blocks/frame -> 6 blocks */
    std::vector<std::vector<AP4_UI08> > frames;
    for (unsigned int g = 0; g < groups_per_unit; ++g) {
        for (size_t k = 0; k < group.size(); ++k) {
            FrameSpec spec = group[k].spec;
            spec.marker_tag = 100 + g * 32 + (unsigned int)k;
            frames.push_back(BuildFrame(spec));
        }
    }
    std::vector<AP4_UI08> stream = ConcatFrames(frames);

    CollectSink sink;
    int end = RunCollect(stream, false, sink);
    TASK_CHECK(end == AP4_ERROR_EOS);
    TASK_CHECK(sink.units.size() == 1);
    TASK_CHECK(sink.rates[0] == 44100);
    TASK_CHECK(sink.units[0].size() == stream.size());
    TASK_CHECK(memcmp(sink.units[0].data(), stream.data(), stream.size()) == 0);

    TASK_CHECK(sink.topo[0].size() == 2);
    const TEntry& e0 = sink.topo[0][0];
    TASK_CHECK(e0.fscod == 1 && e0.bsid == 16 && e0.bsmod == 1);
    TASK_CHECK(e0.acmod == 2 && e0.lfeon == 0);
    TASK_CHECK(e0.num_dep_sub == 2);
    TASK_CHECK(e0.chan_loc == 0x3); /* union, shared 0x200 bit set once */

    const TEntry& e1 = sink.topo[0][1];
    TASK_CHECK(e1.fscod == 1 && e1.bsid == 16 && e1.bsmod == 3);
    TASK_CHECK(e1.acmod == 7 && e1.lfeon == 1);
    TASK_CHECK(e1.num_dep_sub == 3);
    TASK_CHECK(e1.chan_loc == 0x10C); /* 0x4 | 0x8 | 0x104, overlapping Cs once */

    /* sync words remain in original order inside the grouped unit */
    unsigned int syncs = 0;
    for (size_t i = 0; i + 1 < sink.units[0].size(); ++i) {
        if (sink.units[0][i] == 0x0B && sink.units[0][i + 1] == 0x77) ++syncs;
    }
    TASK_CHECK(syncs == frames.size());

    /* stash the stream for the Descriptions case via a file */
    EnsureTestDir();
    TASK_CHECK(WriteFile((std::string(TestDir()) + "/multi_441.ec3").c_str(), stream));
    return 0;
}

/* Little-endian (word-swapped) stream is detected from 0x770B and
   normalized to big-endian in the delivered unit. */
static int
Case_Assembly_LittleEndian(void)
{
    const unsigned int groups = 6; /* 1 block/frame */
    std::vector<std::vector<AP4_UI08> > be_frames;
    std::vector<AP4_UI08> le_stream;
    for (unsigned int g = 0; g < groups; ++g) {
        FrameSpec be;
        be.strmtyp = 0; be.subid = 0; be.fscod = 0; be.numblk = 0;
        be.acmod = 2; be.target_size = 256; be.marker_tag = 700 + g;
        std::vector<AP4_UI08> be_frame = BuildFrame(be);
        be_frames.push_back(be_frame);

        FrameSpec le = be;
        le.little_endian = true;
        std::vector<AP4_UI08> le_frame = BuildFrame(le);
        le_stream.insert(le_stream.end(), le_frame.begin(), le_frame.end());
    }
    TASK_CHECK(le_stream[0] == 0x77 && le_stream[1] == 0x0B); /* LE sync */

    std::vector<AP4_UI08> expected_be = ConcatFrames(be_frames);
    CollectSink sink;
    int end = RunCollect(le_stream, false, sink);
    TASK_CHECK(end == AP4_ERROR_EOS);
    TASK_CHECK(sink.units.size() == 1);
    TASK_CHECK(sink.units[0].size() == expected_be.size());
    TASK_CHECK(memcmp(sink.units[0].data(), expected_be.data(), expected_be.size()) == 0);
    TASK_CHECK(sink.rates[0] == 48000);
    return 0;
}

/*======================================================================
|   GROUP: Descriptions
+=====================================================================*/

/* Pack the multi-program fixture through the real example and verify
   the MP4 sample table timing and every dec3 bitfield, including an
   independently encoded raw dec3 payload. */
static int
Case_Descriptions_AggregatedDec3(void)
{
    EnsureTestDir();
    std::vector<AP4_UI08> stream;
    TASK_CHECK(ReadFile((std::string(TestDir()) + "/multi_441.ec3").c_str(), stream));
    TASK_CHECK(!stream.empty());

    std::string ec3_path = std::string(TestDir()) + "/multi_441.ec3";
    std::string mp4_path = std::string(TestDir()) + "/multi_441.mp4";
    int rc = eac3_pack_example(ec3_path.c_str(), mp4_path.c_str());
    TASK_CHECK(rc == 0);

    OpenedMp4 mp4;
    TASK_CHECK(OpenEc3Mp4(mp4_path.c_str(), mp4));
    TASK_CHECK(mp4.track->GetSampleCount() == 1);
    TASK_CHECK(mp4.track->GetMediaTimeScale() == 44100);

    /* the single sample carries the whole grouped unit */
    AP4_Sample sample;
    AP4_DataBuffer data;
    TASK_CHECK(mp4.track->ReadSample(0, sample, data) == AP4_SUCCESS);
    TASK_CHECK(sample.GetDuration() == 1536);
    TASK_CHECK(data.GetDataSize() == stream.size());
    TASK_CHECK(memcmp(data.GetData(), stream.data(), stream.size()) == 0);

    AP4_Dec3Atom* dec3 = mp4.dec3;
    TASK_CHECK(dec3 != NULL);
    AP4_UI32 expected_rate = 0;
    TASK_CHECK(AP4_Eac3AccessUnitParser::ComputeDataRate((AP4_Size)stream.size(),
                                                        44100, expected_rate) == AP4_SUCCESS);
    TASK_CHECK(dec3->GetDataRate() == expected_rate);
    TASK_CHECK(dec3->GetSubStreams().ItemCount() == 2);

    const AP4_Array<AP4_Dec3Atom::SubStream>& ss = dec3->GetSubStreams();
    TASK_CHECK(ss[0].fscod == 1 && ss[0].bsid == 16 && ss[0].bsmod == 1);
    TASK_CHECK(ss[0].acmod == 2 && ss[0].lfeon == 0);
    TASK_CHECK(ss[0].num_dep_sub == 2 && ss[0].chan_loc == 0x3);
    TASK_CHECK(ss[1].fscod == 1 && ss[1].bsid == 16 && ss[1].bsmod == 3);
    TASK_CHECK(ss[1].acmod == 7 && ss[1].lfeon == 1);
    TASK_CHECK(ss[1].num_dep_sub == 3 && ss[1].chan_loc == 0x10C);

    /* independent bit-level check of the dec3 box payload */
    std::vector<TEntry> expected_entries;
    expected_entries.push_back(ToEntry(ss[0]));
    expected_entries.push_back(ToEntry(ss[1]));
    std::vector<AP4_UI08> expected_raw = ExpectedDec3Raw(expected_rate, expected_entries);
    const AP4_DataBuffer& raw = dec3->GetRawBytes();
    TASK_CHECK(raw.GetDataSize() == expected_raw.size());
    TASK_CHECK(memcmp(raw.GetData(), expected_raw.data(), expected_raw.size()) == 0);

    /* the sample entry channel count follows the primary I0 layout */
    AP4_SampleDescription* sd = mp4.track->GetSampleDescription(0);
    AP4_Eac3SampleDescription* eac3_sd = AP4_DYNAMIC_CAST(AP4_Eac3SampleDescription, sd);
    TASK_CHECK(eac3_sd != NULL);
    TASK_CHECK(eac3_sd->GetChannelCount() == 2);
    return 0;
}

/* The shipped real encoded normal.ec3 goes through the new path and is
   read back with the old-baseline payload and 4608-sample duration. */
static int
Case_Descriptions_NormalEc3(void)
{
    EnsureTestDir();
    std::vector<AP4_UI08> src;
    TASK_CHECK(ReadFile("task_support/normal.ec3", src));
    TASK_CHECK(src.size() == 2304);

    CollectSink sink;
    int end = RunCollect(src, false, sink);
    TASK_CHECK(end == AP4_ERROR_EOS);
    TASK_CHECK(sink.units.size() == 3);
    size_t total = 0;
    for (unsigned int i = 0; i < sink.units.size(); ++i) {
        TASK_CHECK(sink.units[i].size() == 768);
        TASK_CHECK(sink.rates[i] == 48000);
        TASK_CHECK(sink.topo[i].size() == 1);
        const TEntry& e = sink.topo[i][0];
        TASK_CHECK(e.fscod == 0 && e.bsid == 16 && e.acmod == 2 && e.lfeon == 0);
        TASK_CHECK(e.num_dep_sub == 0 && e.chan_loc == 0);
        TASK_CHECK(memcmp(sink.units[i].data(), src.data() + total, 768) == 0);
        total += 768;
    }
    TASK_CHECK(total == src.size());

    std::string mp4_path = std::string(TestDir()) + "/normal_example.mp4";
    int rc = eac3_pack_example("task_support/normal.ec3", mp4_path.c_str());
    TASK_CHECK(rc == 0);

    OpenedMp4 mp4;
    TASK_CHECK(OpenEc3Mp4(mp4_path.c_str(), mp4));
    TASK_CHECK(mp4.track->GetSampleCount() == 3);
    TASK_CHECK(mp4.track->GetMediaTimeScale() == 48000);

    unsigned int duration_sum = 0;
    for (unsigned int i = 0; i < 3; ++i) {
        AP4_Sample     sample;
        AP4_DataBuffer data;
        TASK_CHECK(mp4.track->ReadSample(i, sample, data) == AP4_SUCCESS);
        TASK_CHECK(sample.GetDuration() == 1536);
        duration_sum += sample.GetDuration();
        TASK_CHECK(data.GetDataSize() == 768);
        TASK_CHECK(memcmp(data.GetData(), src.data() + i * 768, 768) == 0);
    }
    TASK_CHECK(duration_sum == 4608);

    TASK_CHECK(mp4.dec3->GetDataRate() == 192); /* ceil(768*8*48000/1536000) */
    TASK_CHECK(mp4.dec3->GetSubStreams().ItemCount() == 1);
    const AP4_Dec3Atom::SubStream& e = mp4.dec3->GetSubStreams()[0];
    TASK_CHECK(e.fscod == 0 && e.bsid == 16 && e.bsmod == 0);
    TASK_CHECK(e.acmod == 2 && e.lfeon == 0);
    TASK_CHECK(e.num_dep_sub == 0 && e.chan_loc == 0);

    std::vector<TEntry> one;
    one.push_back(ToEntry(e));
    std::vector<AP4_UI08> expected_raw = ExpectedDec3Raw(192, one);
    const AP4_DataBuffer& raw = mp4.dec3->GetRawBytes();
    TASK_CHECK(raw.GetDataSize() == expected_raw.size());
    TASK_CHECK(memcmp(raw.GetData(), expected_raw.data(), expected_raw.size()) == 0);
    return 0;
}

/*======================================================================
|   GROUP: Boundaries
+=====================================================================*/

/* A 64-byte addbsi pushes the BSI well past the old fixed 64-byte
   snapshot; byte-by-byte feeding must still deliver the intact frame. */
static int
Case_Boundaries_LongBsi(void)
{
    FrameSpec spec;
    spec.strmtyp = 0; spec.subid = 0; spec.fscod = 0; spec.numblk = 3;
    spec.acmod = 2; spec.bsid = 16;
    spec.addbsie = true;
    spec.addbsil = 63;                 /* (63+1) == 64 addbsi bytes */
    spec.addbsi.resize(64);
    for (unsigned int i = 0; i < 64; ++i) spec.addbsi[i] = (AP4_UI08)(0xA0 + i);
    spec.marker_tag = 909;

    std::vector<AP4_UI08> frame = BuildFrame(spec);
    /* BSI with 64 addbsi bytes is 72 bytes long (572 bits padded),
       already past the old fixed 64-byte header snapshot; plus markers */
    TASK_CHECK(frame.size() == 120);

    /* Independent bit-walk over the constructed header: verify the long
       addbsi is correctly bit-packed and reads back to the exact bytes. */
    struct TestBitReader {
        const std::vector<AP4_UI08>& d;
        unsigned int pos;
        explicit TestBitReader(const std::vector<AP4_UI08>& data) : d(data), pos(0) {}
        unsigned int ReadBits(unsigned int n) {
            unsigned int v = 0;
            for (unsigned int i = 0; i < n; ++i) {
                unsigned int bit = (d[pos >> 3] >> (7 - (pos & 7))) & 1u;
                ++pos;
                v = (v << 1) | bit;
            }
            return v;
        }
    };
    {
        TestBitReader r(frame);
        TASK_CHECK(r.ReadBits(16) == 0x0B77);
        TASK_CHECK(r.ReadBits(2) == 0);    /* strmtyp independent */
        TASK_CHECK(r.ReadBits(3) == 0);    /* substreamid I0 */
        TASK_CHECK(r.ReadBits(11) == frame.size() / 2 - 1); /* frmsiz */
        TASK_CHECK(r.ReadBits(2) == 0);    /* fscod 48k */
        TASK_CHECK(r.ReadBits(2) == 3);    /* numblkscod = 6 blocks */
        TASK_CHECK(r.ReadBits(3) == 2);    /* acmod stereo */
        TASK_CHECK(r.ReadBits(1) == 0);    /* lfeon */
        TASK_CHECK(r.ReadBits(5) == 16);   /* bsid */
        TASK_CHECK(r.ReadBits(5) == 0);    /* dialnorm */
        TASK_CHECK(r.ReadBits(1) == 0);    /* compre */
        TASK_CHECK(r.ReadBits(1) == 0);    /* mixmdate */
        TASK_CHECK(r.ReadBits(1) == 0);    /* infomdate */
        TASK_CHECK(r.ReadBits(1) == 1);    /* addbsie */
        TASK_CHECK(r.ReadBits(6) == 63);   /* addbsil -> 64 bytes */
        for (unsigned int i = 0; i < 64; ++i) {
            TASK_CHECK(r.ReadBits(8) == spec.addbsi[i]);
        }
        TASK_CHECK(r.pos == 572);          /* 54 fixed bits + 6 + 512 */
    }

    CollectSink sink;
    int end = RunCollect(frame, true /* byte by byte */, sink);
    TASK_CHECK(end == AP4_ERROR_EOS);
    TASK_CHECK(sink.units.size() == 1);
    TASK_CHECK(sink.units[0].size() == frame.size());
    TASK_CHECK(memcmp(sink.units[0].data(), frame.data(), frame.size()) == 0);
    TASK_CHECK(sink.topo[0][0].num_dep_sub == 0);
    return 0;
}

/* The oversized unit from the task specification: 32 kHz, two
   independent programs each with one related stream, 1 block per
   frame, 1536 bytes per frame, six time groups -> 24 frames and a
   36864-byte / 1536-sample unit at 6144 kbps (within the 13-bit field).
   Covered byte-by-byte, through eac3_pack_example and the real mp4mux. */
static int
Case_Boundaries_LargeUnit32k(void)
{
    EnsureTestDir();
    const unsigned int groups = 6;
    const unsigned int frame_size = 1536;

    struct SlotDef { unsigned int strm; unsigned int subid; unsigned int acmod;
                     unsigned int lfeon; unsigned int chanmap; unsigned int loc; };
    const SlotDef slots[] = {
        { 0, 0, 2, 0, 0x0000, 0x00 }, /* I0 */
        { 1, 0, 2, 0, 0x0200, 0x02 }, /* D0 of I0: Lrs/Rrs */
        { 0, 1, 2, 0, 0x0000, 0x00 }, /* I1 */
        { 1, 0, 2, 0, 0x0500, 0x05 }, /* D0 of I1: Lc/Rc | Cs */
    };
    const unsigned int slot_count = sizeof(slots) / sizeof(slots[0]);

    std::vector<std::vector<AP4_UI08> > frames;
    for (unsigned int g = 0; g < groups; ++g) {
        for (unsigned int k = 0; k < slot_count; ++k) {
            const SlotDef& d = slots[k];
            FrameSpec spec;
            spec.strmtyp = d.strm;
            spec.subid = d.subid;
            spec.fscod = 2;              /* 32 kHz */
            spec.numblk = 0;              /* 1 block per frame */
            spec.acmod = d.acmod;
            spec.lfeon = d.lfeon;
            spec.bsid = 16;
            spec.chanmap = d.chanmap;
            spec.target_size = frame_size;
            spec.marker_tag = 5000 + g * 16 + k;
            frames.push_back(BuildFrame(spec));
        }
    }
    std::vector<AP4_UI08> stream = ConcatFrames(frames);
    TASK_CHECK(stream.size() == 36864);
    TASK_CHECK(frames.size() == 24);

    /* formula check: 36864*8*32000/(1536*1000) == 6144 */
    AP4_UI32 rate = 0;
    TASK_CHECK(AP4_Eac3AccessUnitParser::ComputeDataRate(36864, 32000, rate) == AP4_SUCCESS);
    TASK_CHECK(rate == 6144);
    TASK_CHECK(rate <= 0x1FFF);

    /* at 48 kHz the same unit would overflow the 13-bit data_rate */
    AP4_UI32 overflow_rate = 0;
    TASK_CHECK(AP4_Eac3AccessUnitParser::ComputeDataRate(36864, 48000, overflow_rate)
               == AP4_ERROR_OUT_OF_RANGE);

    /* byte-by-byte feed with pumping after every byte and EOS at the end */
    CollectSink sink;
    AP4_Eac3AccessUnitParser parser;
    AP4_Eac3AccessUnit unit;
    for (size_t i = 0; i < stream.size(); ++i) {
        AP4_Size n = 1;
        TASK_CHECK(parser.Feed(&stream[i], &n, 0) == AP4_SUCCESS);
        int r = PumpUntilBlocked(parser, unit, sink);
        TASK_CHECK(r == AP4_ERROR_NOT_ENOUGH_DATA || r == AP4_SUCCESS);
        if (r != AP4_ERROR_NOT_ENOUGH_DATA && r != AP4_SUCCESS) {
            TASK_CHECK(false);
            return 1;
        }
    }
    TASK_CHECK(sink.units.size() == 0); /* no boundary confirmation before EOS */
    parser.Feed(NULL, NULL, AP4_BITSTREAM_FLAG_EOS);
    int end = PumpUntilBlocked(parser, unit, sink);
    TASK_CHECK(end == AP4_ERROR_EOS);
    TASK_CHECK(sink.units.size() == 1);
    TASK_CHECK(sink.units[0].size() == 36864);
    TASK_CHECK(memcmp(sink.units[0].data(), stream.data(), stream.size()) == 0);
    TASK_CHECK(sink.rates[0] == 32000);
    TASK_CHECK(sink.topo[0].size() == 2);
    TASK_CHECK(sink.topo[0][0].fscod == 2 && sink.topo[0][0].num_dep_sub == 1);
    TASK_CHECK(sink.topo[0][0].chan_loc == 0x02);
    TASK_CHECK(sink.topo[0][1].fscod == 2 && sink.topo[0][1].num_dep_sub == 1);
    TASK_CHECK(sink.topo[0][1].chan_loc == 0x05);

    /* write the fixture and pack through the example */
    std::string ec3_path = std::string(TestDir()) + "/large_32k.ec3";
    std::string ex_mp4   = std::string(TestDir()) + "/large_32k_example.mp4";
    TASK_CHECK(WriteFile(ec3_path.c_str(), stream));
    TASK_CHECK(eac3_pack_example(ec3_path.c_str(), ex_mp4.c_str()) == 0);

    OpenedMp4 mp4;
    TASK_CHECK(OpenEc3Mp4(ex_mp4.c_str(), mp4));
    TASK_CHECK(mp4.track->GetSampleCount() == 1);
    TASK_CHECK(mp4.track->GetMediaTimeScale() == 32000);
    AP4_Sample smp; AP4_DataBuffer pdata;
    TASK_CHECK(mp4.track->ReadSample(0, smp, pdata) == AP4_SUCCESS);
    TASK_CHECK(smp.GetDuration() == 1536);
    TASK_CHECK(pdata.GetDataSize() == 36864);
    TASK_CHECK(memcmp(pdata.GetData(), stream.data(), stream.size()) == 0);
    TASK_CHECK(mp4.dec3->GetDataRate() == 6144);
    TASK_CHECK(mp4.dec3->GetSubStreams().ItemCount() == 2);
    const AP4_Array<AP4_Dec3Atom::SubStream>& ss = mp4.dec3->GetSubStreams();
    TASK_CHECK(ss[0].fscod == 2 && ss[0].num_dep_sub == 1 && ss[0].chan_loc == 0x02);
    TASK_CHECK(ss[1].fscod == 2 && ss[1].num_dep_sub == 1 && ss[1].chan_loc == 0x05);
    std::vector<TEntry> expected_entries;
    expected_entries.push_back(ToEntry(ss[0]));
    expected_entries.push_back(ToEntry(ss[1]));
    std::vector<AP4_UI08> expected_raw = ExpectedDec3Raw(6144, expected_entries);
    const AP4_DataBuffer& raw = mp4.dec3->GetRawBytes();
    TASK_CHECK(raw.GetDataSize() == expected_raw.size());
    TASK_CHECK(memcmp(raw.GetData(), expected_raw.data(), expected_raw.size()) == 0);

    /* the real rebuilt mp4mux binary must handle the >32767 byte unit */
    std::string cli_mp4 = std::string(TestDir()) + "/large_32k_cli.mp4";
    if (access(".task-build/upstream/mp4mux", X_OK) == 0) {
        char cmd[1200];
        snprintf(cmd, sizeof(cmd),
                 ".task-build/upstream/mp4mux --track ec3:%s %s",
                 ec3_path.c_str(), cli_mp4.c_str());
        int status = system(cmd);
        TASK_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

        OpenedMp4 cli;
        TASK_CHECK(OpenEc3Mp4(cli_mp4.c_str(), cli));
        TASK_CHECK(cli.track->GetSampleCount() == 1);
        TASK_CHECK(cli.track->GetMediaTimeScale() == 32000);
        TASK_CHECK(cli.dec3->GetDataRate() == 6144);
        TASK_CHECK(cli.dec3->GetSubStreams().ItemCount() == 2);
        AP4_Sample csmp; AP4_DataBuffer cdata;
        TASK_CHECK(cli.track->ReadSample(0, csmp, cdata) == AP4_SUCCESS);
        TASK_CHECK(csmp.GetDuration() == 1536 && cdata.GetDataSize() == 36864);
        TASK_CHECK(memcmp(cdata.GetData(), stream.data(), stream.size()) == 0);
    }
    return 0;
}

/* Byte-by-byte feed with interleaved Find calls: the next I0 confirms
   the previous group boundary and delivers the first unit before EOS. */
static int
Case_Boundaries_ByteFeedEos(void)
{
    std::vector<std::vector<AP4_UI08> > frames;
    for (unsigned int f = 0; f < 2; ++f) {
        FrameSpec spec;
        spec.strmtyp = 0; spec.subid = 0; spec.fscod = 0; spec.numblk = 3;
        spec.acmod = 2; spec.target_size = 768; spec.marker_tag = 800 + f;
        frames.push_back(BuildFrame(spec));
    }
    std::vector<AP4_UI08> stream = ConcatFrames(frames);

    AP4_Eac3AccessUnitParser parser;
    AP4_Eac3AccessUnit unit;
    CollectSink sink;

    for (size_t i = 0; i < stream.size(); ++i) {
        AP4_Size n = 1;
        TASK_CHECK(parser.Feed(&stream[i], &n, 0) == AP4_SUCCESS);
        PumpUntilBlocked(parser, unit, sink);
    }
    /* the second frame's I0 boundary confirmed unit 1 while feeding */
    TASK_CHECK(sink.units.size() == 1);
    TASK_CHECK(sink.units[0].size() == 768);
    TASK_CHECK(memcmp(sink.units[0].data(), frames[0].data(), 768) == 0);

    parser.Feed(NULL, NULL, AP4_BITSTREAM_FLAG_EOS);
    int end = PumpUntilBlocked(parser, unit, sink);
    TASK_CHECK(end == AP4_ERROR_EOS);
    TASK_CHECK(sink.units.size() == 2);
    TASK_CHECK(sink.units[1].size() == 768);
    TASK_CHECK(memcmp(sink.units[1].data(), frames[1].data(), 768) == 0);

    /* a further fetch reports clean drain */
    TASK_CHECK(parser.FindAccessUnit(unit) == AP4_ERROR_EOS);
    return 0;
}

/* Bad lengths, residual frames, short units, and broken topology. */
static int
Case_Boundaries_Corruptions(void)
{
    /* 1. declared frame too short for a 64-byte addbsi BSI (bad length) */
    {
        FrameSpec spec;
        spec.strmtyp = 0; spec.subid = 0; spec.fscod = 0; spec.numblk = 3;
        spec.addbsie = true; spec.addbsil = 63;
        spec.addbsi.assign(64, 0x7E);
        spec.target_size = 32; /* truncate the frame / patch frmsiz */
        std::vector<AP4_UI08> bad = BuildFrame(spec);
        TASK_CHECK(bad.size() == 32);
        CollectSink sink;
        int end = RunCollect(bad, false, sink);
        TASK_CHECK(end == AP4_ERROR_CORRUPTED_BITSTREAM);
        TASK_CHECK(sink.units.empty());
    }

    /* 2. complete frame followed by a residual partial frame at EOF */
    {
        FrameSpec good;
        good.strmtyp = 0; good.subid = 0; good.fscod = 0; good.numblk = 3;
        good.acmod = 2; good.target_size = 768; good.marker_tag = 1;
        std::vector<AP4_UI08> frame = BuildFrame(good);
        std::vector<AP4_UI08> stream = frame;
        stream.insert(stream.end(), frame.begin(), frame.begin() + 100);
        CollectSink sink;
        int end = RunCollect(stream, false, sink);
        TASK_CHECK(end == AP4_ERROR_CORRUPTED_BITSTREAM);
    }

    /* 3. only three of the six required blocks (three 1-block frames) */
    {
        std::vector<AP4_UI08> stream;
        for (unsigned int g = 0; g < 3; ++g) {
            FrameSpec spec;
            spec.strmtyp = 0; spec.subid = 0; spec.fscod = 0; spec.numblk = 0;
            spec.acmod = 2; spec.target_size = 256; spec.marker_tag = 20 + g;
            std::vector<AP4_UI08> f = BuildFrame(spec);
            stream.insert(stream.end(), f.begin(), f.end());
        }
        CollectSink sink;
        int end = RunCollect(stream, false, sink);
        TASK_CHECK(end == AP4_ERROR_CORRUPTED_BITSTREAM);
        TASK_CHECK(sink.units.empty());
    }

    /* 4a. stream starts with a dependent substream (no parent I0) */
    {
        FrameSpec spec;
        spec.strmtyp = 1; spec.subid = 0; spec.fscod = 0; spec.numblk = 3;
        spec.chanmap = 0x0200; spec.target_size = 256;
        CollectSink sink;
        TASK_CHECK(RunCollect(BuildFrame(spec), false, sink) == AP4_ERROR_CORRUPTED_BITSTREAM);
    }

    /* 4b. skipped independent id (I0 then I2) */
    {
        std::vector<AP4_UI08> stream;
        FrameSpec i0; i0.strmtyp = 0; i0.subid = 0; i0.numblk = 3; i0.target_size = 256;
        FrameSpec i2; i2.strmtyp = 0; i2.subid = 2; i2.numblk = 3; i2.target_size = 256;
        std::vector<AP4_UI08> f0 = BuildFrame(i0), f2 = BuildFrame(i2);
        stream.insert(stream.end(), f0.begin(), f0.end());
        stream.insert(stream.end(), f2.begin(), f2.end());
        CollectSink sink;
        TASK_CHECK(RunCollect(stream, false, sink) == AP4_ERROR_CORRUPTED_BITSTREAM);
    }

    /* 4c. skipped related id (I0 then D1 without D0) */
    {
        std::vector<AP4_UI08> stream;
        FrameSpec i0; i0.strmtyp = 0; i0.subid = 0; i0.numblk = 3; i0.target_size = 256;
        FrameSpec d1; d1.strmtyp = 1; d1.subid = 1; d1.numblk = 3; d1.chanmap = 0x0200; d1.target_size = 256;
        std::vector<AP4_UI08> f0 = BuildFrame(i0), fd = BuildFrame(d1);
        stream.insert(stream.end(), f0.begin(), f0.end());
        stream.insert(stream.end(), fd.begin(), fd.end());
        CollectSink sink;
        TASK_CHECK(RunCollect(stream, false, sink) == AP4_ERROR_CORRUPTED_BITSTREAM);
    }

    /* 4d. established topology {I0,I1} then the final group misses I1 */
    {
        std::vector<AP4_UI08> stream;
        FrameSpec a0; a0.strmtyp = 0; a0.subid = 0; a0.numblk = 3; a0.target_size = 256;
        FrameSpec a1; a1.strmtyp = 0; a1.subid = 1; a1.numblk = 3; a1.target_size = 256;
        FrameSpec b0; b0.strmtyp = 0; b0.subid = 0; b0.numblk = 3; b0.target_size = 256;
        std::vector<AP4_UI08> f0 = BuildFrame(a0), f1 = BuildFrame(a1), f2 = BuildFrame(b0);
        stream.insert(stream.end(), f0.begin(), f0.end()); /* group 1 I0 */
        stream.insert(stream.end(), f1.begin(), f1.end()); /* group 1 I1 */
        stream.insert(stream.end(), f2.begin(), f2.end()); /* group 2 I0 only */
        CollectSink sink;
        int end = RunCollect(stream, false, sink);
        TASK_CHECK(end == AP4_ERROR_CORRUPTED_BITSTREAM);
        TASK_CHECK(sink.units.size() == 1); /* the complete first group made one unit */
    }

    /* 4e. dependent stream without explicit chanmap (chanmape=0) */
    {
        /* hand-build the minimal header with chanmape=0; the parser must
           reject a related stream that does not advertise its chanmap */
        TaskBitWriter w;
        w.Write(0x0B77, 16);
        w.Write(1, 2);   /* strmtyp = dependent */
        w.Write(0, 3);   /* substreamid 0 */
        w.Write(127, 11);/* frmsiz -> 256 bytes */
        w.Write(0, 2);   /* fscod 48k */
        w.Write(3, 2);   /* numblkscod = 6 blocks */
        w.Write(2, 3);   /* acmod stereo */
        w.Write(0, 1);   /* lfeon */
        w.Write(16, 5);  /* bsid */
        w.Write(0, 5);   /* dialnorm */
        w.Write(0, 1);   /* compre */
        w.Write(0, 1);   /* chanmape = 0 -> must fail */
        w.Write(0, 1);   /* mixmdate */
        w.Write(0, 1);   /* infomdate */
        w.Write(0, 1);   /* addbsie */
        std::vector<AP4_UI08> raw = w.Take();
        while (raw.size() < 256) raw.push_back(0);
        raw[2] = (AP4_UI08)((raw[2] & 0xF8) | ((256 / 2 - 1) >> 8 & 0x07));
        raw[3] = (AP4_UI08)(256 / 2 - 1);
        CollectSink sink;
        TASK_CHECK(RunCollect(raw, false, sink) == AP4_ERROR_CORRUPTED_BITSTREAM);
    }

    /* 4f. unsupported half sample rate fscod=3 */
    {
        FrameSpec spec;
        spec.strmtyp = 0; spec.subid = 0; spec.fscod = 3; spec.numblk = 3;
        spec.target_size = 256;
        CollectSink sink;
        TASK_CHECK(RunCollect(BuildFrame(spec), false, sink) == AP4_ERROR_CORRUPTED_BITSTREAM);
    }

    /* 4g. unsupported bsid (not 16) */
    {
        FrameSpec spec;
        spec.strmtyp = 0; spec.subid = 0; spec.fscod = 0; spec.numblk = 3;
        spec.bsid = 15; spec.target_size = 256;
        CollectSink sink;
        TASK_CHECK(RunCollect(BuildFrame(spec), false, sink) == AP4_ERROR_CORRUPTED_BITSTREAM);
    }

    /* 4h. reserved strmtyp=2 */
    {
        FrameSpec spec;
        spec.strmtyp = 2; spec.subid = 0; spec.fscod = 0; spec.numblk = 3;
        spec.target_size = 256;
        CollectSink sink;
        TASK_CHECK(RunCollect(BuildFrame(spec), false, sink) == AP4_ERROR_CORRUPTED_BITSTREAM);
    }

    /* base 5.1 replacement bits in a dependent chanmap add no chan_loc */
    {
        FrameSpec spec;
        spec.strmtyp = 1; spec.subid = 0; spec.fscod = 0; spec.numblk = 3;
        spec.acmod = 6; spec.lfeon = 1;             /* base 5.1 */
        spec.chanmap = 0xFFFF;                      /* all bits, incl. base positions */
        spec.target_size = 256;
        std::vector<AP4_UI08> stream = BuildFrame(spec);
        /* a dependent-only stream cannot start a group; pair it with I0 */
        FrameSpec i0;
        i0.strmtyp = 0; i0.subid = 0; i0.fscod = 0; i0.numblk = 3;
        i0.acmod = 6; i0.lfeon = 1; i0.target_size = 256;
        std::vector<AP4_UI08> f0 = BuildFrame(i0);
        stream.insert(stream.begin(), f0.begin(), f0.end());
        CollectSink sink;
        int end = RunCollect(stream, false, sink);
        TASK_CHECK(end == AP4_ERROR_EOS);
        TASK_CHECK(sink.units.size() == 1);
        TASK_CHECK(sink.topo[0].size() == 1);
        TASK_CHECK(sink.topo[0][0].num_dep_sub == 1);
        /* only the nine extra-location bits map; base 5.1 bits and the
           undefined 0x0004 position are not part of chan_loc */
        TASK_CHECK(sink.topo[0][0].chan_loc == 0x1FF);
    }

    /* the real mp4mux must also exit non-zero on a truncated bad input */
    {
        EnsureTestDir();
        std::string bad_path = std::string(TestDir()) + "/bad_trunc.ec3";
        std::string out_path = std::string(TestDir()) + "/bad_trunc.mp4";
        FrameSpec good;
        good.strmtyp = 0; good.subid = 0; good.fscod = 0; good.numblk = 0;
        good.acmod = 2; good.target_size = 256;
        std::vector<AP4_UI08> frame = BuildFrame(good);
        std::vector<AP4_UI08> trunc = frame;
        trunc.resize(frame.size() - 40); /* cut mid-frame, no EOS possibility */
        TASK_CHECK(WriteFile(bad_path.c_str(), trunc));
        if (access(".task-build/upstream/mp4mux", X_OK) == 0) {
            char cmd[1200];
            snprintf(cmd, sizeof(cmd),
                     ".task-build/upstream/mp4mux --track ec3:%s %s 2>/dev/null",
                     bad_path.c_str(), out_path.c_str());
            int status = system(cmd);
            TASK_CHECK(WIFEXITED(status) && WEXITSTATUS(status) != 0);
            /* no seemingly-successful truncated output may remain */
            TASK_CHECK(access(out_path.c_str(), F_OK) != 0);
        }
    }
    return 0;
}

/* Terminal error state is sticky until Reset; Reset clears every
   incomplete header/program/unit state and allows normal reuse. */
static int
Case_Boundaries_ResetReuse(void)
{
    FrameSpec bad_spec;
    bad_spec.strmtyp = 0; bad_spec.subid = 0; bad_spec.fscod = 3; /* half rate */
    bad_spec.target_size = 256;
    std::vector<AP4_UI08> bad = BuildFrame(bad_spec);

    FrameSpec good_spec;
    good_spec.strmtyp = 0; good_spec.subid = 0; good_spec.fscod = 0; good_spec.numblk = 3;
    good_spec.acmod = 2; good_spec.target_size = 768; good_spec.marker_tag = 4242;
    std::vector<AP4_UI08> good = BuildFrame(good_spec);

    AP4_Eac3AccessUnitParser parser;
    AP4_Eac3AccessUnit unit;

    /* feed the bad stream + EOS and confirm the terminal error */
    AP4_Size n = (AP4_Size)bad.size();
    TASK_CHECK(parser.Feed(bad.data(), &n, 0) == AP4_SUCCESS);
    parser.Feed(NULL, NULL, AP4_BITSTREAM_FLAG_EOS);
    TASK_CHECK(parser.FindAccessUnit(unit) == AP4_ERROR_CORRUPTED_BITSTREAM);
    TASK_CHECK(parser.FindAccessUnit(unit) == AP4_ERROR_CORRUPTED_BITSTREAM);

    /* Reset clears the fatal state and all assembly state */
    TASK_CHECK(parser.Reset() == AP4_SUCCESS);
    n = (AP4_Size)good.size();
    TASK_CHECK(parser.Feed(good.data(), &n, 0) == AP4_SUCCESS);
    parser.Feed(NULL, NULL, AP4_BITSTREAM_FLAG_EOS);
    TASK_CHECK(parser.FindAccessUnit(unit) == AP4_SUCCESS);
    TASK_CHECK(unit.m_Data.GetDataSize() == good.size());
    TASK_CHECK(memcmp(unit.m_Data.GetData(), good.data(), good.size()) == 0);
    TASK_CHECK(unit.m_SampleRate == 48000 && unit.m_Duration == 1536);
    TASK_CHECK(parser.FindAccessUnit(unit) == AP4_ERROR_EOS);

    /* Reset while a good unit is half-fed: incomplete state is discarded */
    TASK_CHECK(parser.Reset() == AP4_SUCCESS);
    AP4_Size half = 100;
    TASK_CHECK(parser.Feed(good.data(), &half, 0) == AP4_SUCCESS);
    TASK_CHECK(parser.FindAccessUnit(unit) == AP4_ERROR_NOT_ENOUGH_DATA);
    TASK_CHECK(parser.Reset() == AP4_SUCCESS);

    n = (AP4_Size)good.size();
    TASK_CHECK(parser.Feed(good.data(), &n, 0) == AP4_SUCCESS);
    parser.Feed(NULL, NULL, AP4_BITSTREAM_FLAG_EOS);
    TASK_CHECK(parser.FindAccessUnit(unit) == AP4_SUCCESS);
    TASK_CHECK(unit.m_Data.GetDataSize() == good.size());
    TASK_CHECK(memcmp(unit.m_Data.GetData(), good.data(), good.size()) == 0);
    TASK_CHECK(parser.FindAccessUnit(unit) == AP4_ERROR_EOS);

    /* the delivered result stays owned by the caller across further calls */
    std::vector<AP4_UI08> kept(unit.m_Data.GetData(),
                              unit.m_Data.GetData() + unit.m_Data.GetDataSize());
    TASK_CHECK(parser.Reset() == AP4_SUCCESS);
    TASK_CHECK(kept.size() == good.size());
    TASK_CHECK(memcmp(kept.data(), good.data(), good.size()) == 0);
    return 0;
}

/*----------------------------------------------------------------------
|   case registry (consumed by task_support/driver.c)
+---------------------------------------------------------------------*/
const struct task_case task_cases[] = {
    { "Assembly",     "Blocks1236",          Case_Assembly_Blocks1236 },
    { "Assembly",     "MultiPrograms",       Case_Assembly_MultiPrograms },
    { "Assembly",     "LittleEndian",        Case_Assembly_LittleEndian },
    { "Descriptions", "AggregatedDec3",      Case_Descriptions_AggregatedDec3 },
    { "Descriptions", "NormalEc3",           Case_Descriptions_NormalEc3 },
    { "Boundaries",   "LongBsi",            Case_Boundaries_LongBsi },
    { "Boundaries",   "LargeUnit32k",        Case_Boundaries_LargeUnit32k },
    { "Boundaries",   "ByteFeedEos",         Case_Boundaries_ByteFeedEos },
    { "Boundaries",   "Corruptions",        Case_Boundaries_Corruptions },
    { "Boundaries",   "ResetReuse",          Case_Boundaries_ResetReuse },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
