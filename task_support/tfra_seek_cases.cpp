/*****************************************************************
|
|    Task tests: tfra-driven AP4_LinearReader::SeekTo positioning
|
|    These cases build small unencrypted fragmented MP4 images in
|    memory and verify that SeekTo lands on the exact sample named by
|    the tfra (moof_offset, traf_number, trun_number, sample_number)
|    coordinate, independently for every enabled track.
|
*****************************************************************/

#include "Ap4.h"
#include "Ap4LinearReader.h"
#include "Ap4SyntheticSampleTable.h"
#include "Ap4TfhdAtom.h"
#include "Ap4TfdtAtom.h"
#include "Ap4TrexAtom.h"
#include "Ap4TrunAtom.h"
#include "Ap4TfraAtom.h"
#include "Ap4MfroAtom.h"
#include "Ap4MfhdAtom.h"
#include "Ap4ByteStream.h"
#include "check.h"

#include <cstdio>
#include <cstring>
#include <vector>

/*----------------------------------------------------------------------
|   local helpers
+---------------------------------------------------------------------*/
namespace {

#define CK(x) do { if (!task_check(!!(x), #x, __FILE__, __LINE__)) { \
    return false; } } while (0)

const AP4_UI32 TRACK_A = 1;
const AP4_UI32 TRACK_B = 2;
const AP4_UI32 TS_A    = 1000; // track A media timescale
const AP4_UI32 TS_B    = 500;  // track B media timescale (different base)
const AP4_UI32 DUR_A   = 10;   // track A sample duration (TS_A units)
const AP4_UI32 DUR_B   = 5;    // track B sample duration (TS_B units)
const AP4_Size SIZE_A  = 8;
const AP4_Size SIZE_B  = 4;

struct ExpectedSample {
    AP4_UI32 track_id;
    AP4_UI64 dts;
    AP4_UI32 cts_delta;
    AP4_UI32 duration;
    AP4_Size size;
    unsigned char fill;
};

struct FragmentSpec {
    bool has_a;
    bool has_b;
    bool tfdt_a;
    bool tfdt_b;
    unsigned int a_runs;       // trun count in track A traf
    unsigned int a_per_run;    // samples per trun in track A traf
    unsigned int b_samples;    // track B samples in a single trun
    AP4_UI64 tfdt_a_time;
    AP4_UI64 tfdt_b_time;
    bool rich_trun;            // track A uses per-sample trun fields + cto
};

struct BuiltFile {
    AP4_MemoryByteStream* stream;
    AP4_Movie*            movie;
    std::vector<AP4_Position> payload_starts;
    std::vector<AP4_Size>     payload_sizes;
};

struct SampleCounters {
    unsigned int a;
    unsigned int b;
    SampleCounters() : a(0), b(0) {}
};

unsigned char
FillByte(AP4_UI32 track_id, unsigned int index)
{
    return (unsigned char)((track_id == TRACK_A ? 0x10 : 0x20) + (index & 0x7F));
}

// one sample description, kept alive for the whole test process
AP4_SampleDescription*
SharedDescription()
{
    static AP4_SampleDescription* s_desc = NULL;
    if (s_desc == NULL) {
        AP4_ByteStream* source = NULL;
        if (AP4_FAILED(AP4_FileByteStream::Create(
                "Test/Data/video-h264-001.mp4",
                AP4_FileByteStream::STREAM_MODE_READ, source))) {
            return NULL;
        }
        // intentionally leaked: the description (not owned by the test
        // tracks) must outlive every movie built in these cases
        AP4_File* file = new AP4_File(*source, true);
        AP4_Movie* m = file->GetMovie();
        if (m == NULL) return NULL;
        AP4_Track* t = m->GetTrack(AP4_Track::TYPE_VIDEO);
        if (t == NULL) return NULL;
        s_desc = t->GetSampleDescription(0);
    }
    return s_desc;
}

AP4_Track*
MakeTrack(AP4_Movie&              movie,
          AP4_SampleDescription*  description,
          AP4_UI32                track_id,
          AP4_UI32                media_ts)
{
    AP4_SyntheticSampleTable* table = new AP4_SyntheticSampleTable();
    if (AP4_FAILED(table->AddSampleDescription(description, false))) {
        delete table;
        return NULL;
    }
    AP4_Track* track = new AP4_Track(AP4_Track::TYPE_VIDEO,
                                     table,
                                     track_id,
                                     1000,
                                     0,
                                     media_ts,
                                     0,
                                     "und",
                                     320 << 16,
                                     240 << 16);
    if (AP4_FAILED(movie.AddTrack(track))) {
        delete track;
        return NULL;
    }
    return track;
}

bool
WritePayload(AP4_MemoryByteStream& out,
             AP4_UI32              track_id,
             unsigned int          index,
             AP4_Size              size,
             SampleCounters&       counters,
             BuiltFile&            built)
{
    AP4_Position start = 0;
    out.Tell(start);
    unsigned char buf[64];
    CK(size <= sizeof(buf));
    std::memset(buf, FillByte(track_id, index), size);
    CK(AP4_SUCCEEDED(out.Write(buf, size)));
    built.payload_starts.push_back(start);
    built.payload_sizes.push_back(size);
    if (track_id == TRACK_A) counters.a++; else counters.b++;
    return true;
}

// build one moof+mdat fragment at the current stream position
bool
BuildFragment(AP4_MemoryByteStream& out,
              const FragmentSpec&   spec,
              AP4_UI32              sequence,
              SampleCounters&       counters,
              BuiltFile&            built)
{
    AP4_ContainerAtom moof(AP4_ATOM_TYPE_MOOF);
    moof.AddChild(new AP4_MfhdAtom(sequence));

    std::vector<AP4_TrunAtom*> a_truns;
    AP4_TrunAtom* b_trun = NULL;

    if (spec.has_a) {
        AP4_ContainerAtom* traf = new AP4_ContainerAtom(AP4_ATOM_TYPE_TRAF);
        moof.AddChild(traf);
        AP4_Flags tfhd_flags = AP4_TFHD_FLAG_DEFAULT_BASE_IS_MOOF |
                               AP4_TFHD_FLAG_DEFAULT_SAMPLE_DURATION_PRESENT |
                               AP4_TFHD_FLAG_DEFAULT_SAMPLE_SIZE_PRESENT |
                               AP4_TFHD_FLAG_DEFAULT_SAMPLE_FLAGS_PRESENT;
        traf->AddChild(new AP4_TfhdAtom(tfhd_flags, TRACK_A, 0, 0,
                                        DUR_A, SIZE_A, 0));
        if (spec.tfdt_a) {
            traf->AddChild(new AP4_TfdtAtom(0, spec.tfdt_a_time));
        }
        for (unsigned int r=0; r<spec.a_runs; r++) {
            AP4_Flags trun_flags = AP4_TRUN_FLAG_DATA_OFFSET_PRESENT;
            if (spec.rich_trun) {
                trun_flags |= AP4_TRUN_FLAG_SAMPLE_DURATION_PRESENT |
                              AP4_TRUN_FLAG_SAMPLE_SIZE_PRESENT |
                              AP4_TRUN_FLAG_SAMPLE_COMPOSITION_TIME_OFFSET_PRESENT;
            }
            AP4_TrunAtom* trun = new AP4_TrunAtom(trun_flags, 0, 0);
            AP4_Array<AP4_TrunAtom::Entry> entries;
            for (unsigned int k=0; k<spec.a_per_run; k++) {
                AP4_TrunAtom::Entry e;
                if (spec.rich_trun) {
                    e.sample_duration = DUR_A;
                    e.sample_size = SIZE_A;
                    e.sample_composition_time_offset = 2;
                }
                entries.Append(e);
            }
            CK(AP4_SUCCEEDED(trun->SetEntries(entries)));
            traf->AddChild(trun);
            a_truns.push_back(trun);
        }
    }

    if (spec.has_b) {
        AP4_ContainerAtom* traf = new AP4_ContainerAtom(AP4_ATOM_TYPE_TRAF);
        moof.AddChild(traf);
        AP4_Flags tfhd_flags = AP4_TFHD_FLAG_DEFAULT_BASE_IS_MOOF |
                               AP4_TFHD_FLAG_DEFAULT_SAMPLE_DURATION_PRESENT |
                               AP4_TFHD_FLAG_DEFAULT_SAMPLE_SIZE_PRESENT |
                               AP4_TFHD_FLAG_DEFAULT_SAMPLE_FLAGS_PRESENT;
        traf->AddChild(new AP4_TfhdAtom(tfhd_flags, TRACK_B, 0, 0,
                                        DUR_B, SIZE_B, 0));
        if (spec.tfdt_b) {
            traf->AddChild(new AP4_TfdtAtom(0, spec.tfdt_b_time));
        }
        b_trun = new AP4_TrunAtom(AP4_TRUN_FLAG_DATA_OFFSET_PRESENT, 0, 0);
        AP4_Array<AP4_TrunAtom::Entry> entries;
        for (unsigned int k=0; k<spec.b_samples; k++) {
            entries.Append(AP4_TrunAtom::Entry());
        }
        CK(AP4_SUCCEEDED(b_trun->SetEntries(entries)));
        traf->AddChild(b_trun);
    }

    // payload layout: all track A runs first (trun order), then track B
    AP4_UI32 body = (AP4_UI32)moof.GetSize() + 8;
    AP4_SI32 cursor = (AP4_SI32)body;
    for (size_t r=0; r<a_truns.size(); r++) {
        a_truns[r]->SetDataOffset(cursor);
        cursor += (AP4_SI32)(spec.a_per_run * SIZE_A);
    }
    if (b_trun) {
        b_trun->SetDataOffset(cursor);
        cursor += (AP4_SI32)(spec.b_samples * SIZE_B);
    }
    AP4_UI32 payload_total = (AP4_UI32)(cursor - (AP4_SI32)body);

    CK(AP4_SUCCEEDED(moof.Write(out)));
    CK(AP4_SUCCEEDED(out.WriteUI32(8 + payload_total)));
    CK(AP4_SUCCEEDED(out.WriteUI32(AP4_ATOM_TYPE_MDAT)));

    unsigned int a_index = counters.a;
    for (unsigned int r=0; r<spec.a_runs; r++) {
        for (unsigned int k=0; k<spec.a_per_run; k++) {
            if (!WritePayload(out, TRACK_A, a_index++, SIZE_A, counters, built)) {
                return false;
            }
        }
    }
    unsigned int b_index = counters.b;
    for (unsigned int k=0; k<spec.b_samples; k++) {
        if (!WritePayload(out, TRACK_B, b_index++, SIZE_B, counters, built)) {
            return false;
        }
    }
    return true;
}

// expected storage-order sample sequence of the whole two-track file.
// global sample index here also matches BuiltFile::payload_starts index.
std::vector<ExpectedSample>
BuildExpectations()
{
    std::vector<ExpectedSample> v;
    // fragment 0: A 4 samples (two runs of two), B 2 samples
    for (unsigned int i=0; i<4; i++) {
        ExpectedSample e = { TRACK_A, (AP4_UI64)i*DUR_A, 0, DUR_A, SIZE_A,
                             FillByte(TRACK_A, i) };
        v.push_back(e);
    }
    for (unsigned int i=0; i<2; i++) {
        ExpectedSample e = { TRACK_B, (AP4_UI64)i*DUR_B, 0, DUR_B, SIZE_B,
                             FillByte(TRACK_B, i) };
        v.push_back(e);
    }
    // fragment 1: A only, rich trun (cto=2), dts 40,50
    for (unsigned int i=0; i<2; i++) {
        ExpectedSample e = { TRACK_A, 40 + (AP4_UI64)i*DUR_A, 2, DUR_A, SIZE_A,
                             FillByte(TRACK_A, 4+i) };
        v.push_back(e);
    }
    // fragment 2: A (no tfdt) dts 60,70; B tfdt=15 dts 15,20
    for (unsigned int i=0; i<2; i++) {
        ExpectedSample e = { TRACK_A, 60 + (AP4_UI64)i*DUR_A, 0, DUR_A, SIZE_A,
                             FillByte(TRACK_A, 6+i) };
        v.push_back(e);
    }
    for (unsigned int i=0; i<2; i++) {
        ExpectedSample e = { TRACK_B, 15 + (AP4_UI64)i*DUR_B, 0, DUR_B, SIZE_B,
                             FillByte(TRACK_B, 2+i) };
        v.push_back(e);
    }
    return v;
}

// build the standard 3-fragment file without an mfra (each test appends
// its own index so coordinates can be exercised precisely)
BuiltFile*
BuildStandardFile()
{
    AP4_SampleDescription* desc = SharedDescription();
    if (desc == NULL) return NULL;

    BuiltFile* built = new BuiltFile();
    built->stream = new AP4_MemoryByteStream();
    built->movie = new AP4_Movie(1000, 0);
    if (MakeTrack(*built->movie, desc, TRACK_A, TS_A) == NULL ||
        MakeTrack(*built->movie, desc, TRACK_B, TS_B) == NULL) {
        delete built;
        return NULL;
    }
    AP4_ContainerAtom* mvex = new AP4_ContainerAtom(AP4_ATOM_TYPE_MVEX);
    mvex->AddChild(new AP4_TrexAtom(TRACK_A, 1, DUR_A, SIZE_A, 0));
    mvex->AddChild(new AP4_TrexAtom(TRACK_B, 1, DUR_B, SIZE_B, 0));
    built->movie->GetMoovAtom()->AddChild(mvex);

    SampleCounters counters;
    FragmentSpec f0 = { true, true,  true, true,  2, 2, 2, 0,  0, false };
    FragmentSpec f1 = { true, false, true, false, 1, 2, 0, 40, 0, true  };
    FragmentSpec f2 = { true, true,  false, true, 1, 2, 2, 0, 15, false };
    if (!BuildFragment(*built->stream, f0, 1, counters, *built) ||
        !BuildFragment(*built->stream, f1, 2, counters, *built) ||
        !BuildFragment(*built->stream, f2, 3, counters, *built)) {
        delete built;
        return NULL;
    }
    if (AP4_FAILED(built->stream->Seek(0))) {
        delete built;
        return NULL;
    }
    return built;
}

void
ReleaseBuiltFile(BuiltFile* built)
{
    if (!built) return;
    built->stream->Release();
    delete built->movie;
    delete built;
}

// enumerate top-level atom offsets, stopping at the mfra
std::vector<AP4_Position>
FindMoofOffsets(AP4_MemoryByteStream& stream)
{
    std::vector<AP4_Position> offsets;
    AP4_LargeSize size = 0;
    stream.GetSize(size);
    AP4_Position pos = 0;
    stream.Seek(0);
    while (pos + 8 <= size) {
        AP4_UI32 atom_size = 0, atom_type = 0;
        if (AP4_FAILED(stream.Seek(pos))) break;
        if (AP4_FAILED(stream.ReadUI32(atom_size))) break;
        if (AP4_FAILED(stream.ReadUI32(atom_type))) break;
        if (atom_size < 8 || pos + atom_size > size) break;
        if (atom_type == AP4_ATOM_TYPE_MOOF) offsets.push_back(pos);
        if (atom_type == AP4_ATOM_TYPE_MFRA) break;
        pos += atom_size;
    }
    stream.Seek(0);
    return offsets;
}

// position a stream at its end so a trailing index is appended rather
// than overwriting the first atom
bool
SeekToEnd(AP4_MemoryByteStream& stream)
{
    AP4_LargeSize stream_end = 0;
    CK(AP4_SUCCEEDED(stream.GetSize(stream_end)));
    CK(AP4_SUCCEEDED(stream.Seek(stream_end)));
    return true;
}

// append an mfra built from AP4_TfraAtom objects
bool
AppendAtomMfra(BuiltFile& built,
               const AP4_TfraAtom::Entry* a_entries, unsigned int a_count,
               const AP4_TfraAtom::Entry* b_entries, unsigned int b_count)
{
    // the helpers above rewind the stream: position at the end so the
    // index is appended rather than overwriting the first fragment
    CK(SeekToEnd(*built.stream));

    AP4_ContainerAtom mfra(AP4_ATOM_TYPE_MFRA);
    if (a_count) {
        AP4_TfraAtom* tfra_a = new AP4_TfraAtom(TRACK_A);
        for (unsigned int i=0; i<a_count; i++) {
            CK(AP4_SUCCEEDED(tfra_a->AddEntry(a_entries[i].m_Time,
                                              a_entries[i].m_MoofOffset,
                                              a_entries[i].m_TrafNumber,
                                              a_entries[i].m_TrunNumber,
                                              a_entries[i].m_SampleNumber)));
        }
        mfra.AddChild(tfra_a);
    }
    if (b_count) {
        AP4_TfraAtom* tfra_b = new AP4_TfraAtom(TRACK_B);
        for (unsigned int i=0; i<b_count; i++) {
            CK(AP4_SUCCEEDED(tfra_b->AddEntry(b_entries[i].m_Time,
                                              b_entries[i].m_MoofOffset,
                                              b_entries[i].m_TrafNumber,
                                              b_entries[i].m_TrunNumber,
                                              b_entries[i].m_SampleNumber)));
        }
        mfra.AddChild(tfra_b);
    }
    mfra.AddChild(new AP4_MfroAtom((AP4_UI32)mfra.GetSize()+16));
    CK(AP4_SUCCEEDED(mfra.Write(*built.stream)));
    CK(AP4_SUCCEEDED(built.stream->Seek(0)));
    return true;
}

// read the samples named by a list of master expectation indices, in
// storage order, comparing offset, DTS, CTS, duration and payload
bool
ReadByIndices(AP4_LinearReader&                  reader,
              const BuiltFile&                  built,
              const std::vector<ExpectedSample>& expected,
              const std::vector<size_t>&        indices)
{
    for (size_t n=0; n<indices.size(); n++) {
        size_t i = indices[n];
        AP4_Sample sample;
        AP4_DataBuffer data;
        AP4_UI32 track_id = 0;
        AP4_Result r = reader.ReadNextSample(sample, data, track_id);
        if (AP4_FAILED(r)) {
            std::fprintf(stderr, "read failed at expected index %u: %d\n",
                         (unsigned)i, r);
            return false;
        }
        const ExpectedSample& e = expected[i];
        if (track_id != e.track_id ||
            sample.GetDts() != e.dts ||
            sample.GetCtsDelta() != e.cts_delta ||
            sample.GetDuration() != e.duration ||
            sample.GetDescriptionIndex() != 0 ||
            sample.GetSize() != e.size ||
            sample.GetOffset() != built.payload_starts[i] ||
            data.GetDataSize() != e.size) {
            std::fprintf(stderr,
                "sample mismatch at %u: got track=%u dts=%llu cto=%u dur=%u "
                "size=%u off=%llu want off=%llu\n",
                (unsigned)i, track_id,
                (unsigned long long)sample.GetDts(),
                sample.GetCtsDelta(), sample.GetDuration(),
                sample.GetSize(),
                (unsigned long long)sample.GetOffset(),
                (unsigned long long)built.payload_starts[i]);
            return false;
        }
        const unsigned char* p = data.GetData();
        for (AP4_Size k=0; k<e.size; k++) {
            if (p[k] != e.fill) {
                std::fprintf(stderr, "payload mismatch at %u byte %u\n",
                             (unsigned)i, (unsigned)k);
                return false;
            }
        }
    }
    return true;
}

bool
ExpectEos(AP4_LinearReader& reader)
{
    AP4_Sample s;
    AP4_DataBuffer d;
    AP4_UI32 tid = 0;
    AP4_Result r = reader.ReadNextSample(s, d, tid);
    if (AP4_SUCCEEDED(r)) {
        std::fprintf(stderr, "expected EOS, got track=%u dts=%llu\n",
                     tid, (unsigned long long)s.GetDts());
        return false;
    }
    return true;
}

/*----------------------------------------------------------------------
|   RecordingStream: records every byte range read, so a seek can be
|   proven not to touch mdat payload regions.
+---------------------------------------------------------------------*/
class RecordingStream : public AP4_ByteStream {
public:
    struct Range { AP4_Position start; AP4_Position end; };

    RecordingStream(AP4_ByteStream* inner) :
        m_Inner(inner), m_Position(0), m_ReferenceCount(1) {
        m_Inner->AddReference();
    }

    const std::vector<Range>& GetRanges() const { return m_Ranges; }

    AP4_Result ReadPartial(void* buffer, AP4_Size bytes_to_read,
                           AP4_Size& bytes_read) {
        AP4_Result r = m_Inner->ReadPartial(buffer, bytes_to_read, bytes_read);
        if (AP4_SUCCEEDED(r) && bytes_read > 0) {
            Range rg = { m_Position, m_Position + bytes_read };
            m_Ranges.push_back(rg);
            m_Position += bytes_read;
        }
        return r;
    }
    AP4_Result WritePartial(const void* b, AP4_Size n, AP4_Size& w) {
        return m_Inner->WritePartial(b, n, w);
    }
    AP4_Result Seek(AP4_Position position) {
        AP4_Result r = m_Inner->Seek(position);
        if (AP4_SUCCEEDED(r)) m_Position = position;
        return r;
    }
    AP4_Result Tell(AP4_Position& position) {
        position = m_Position;
        return AP4_SUCCESS;
    }
    AP4_Result GetSize(AP4_LargeSize& size) { return m_Inner->GetSize(size); }
    void AddReference() { m_ReferenceCount++; }
    void Release() { if (--m_ReferenceCount == 0) delete this; }

protected:
    ~RecordingStream() { m_Inner->Release(); }

private:
    AP4_ByteStream*    m_Inner;
    AP4_Position       m_Position;
    std::vector<Range> m_Ranges;
    AP4_Cardinal       m_ReferenceCount;
};

bool
RangesAvoidPayloads(const RecordingStream& recorder,
                    const BuiltFile& built)
{
    const std::vector<RecordingStream::Range>& ranges = recorder.GetRanges();
    for (size_t i=0; i<ranges.size(); i++) {
        for (size_t j=0; j<built.payload_starts.size(); j++) {
            AP4_Position p0 = built.payload_starts[j];
            AP4_Position p1 = p0 + built.payload_sizes[j];
            if (ranges[i].start < p1 && ranges[i].end > p0) {
                std::fprintf(stderr,
                    "seek read [%llu,%llu) intersects payload [%llu,%llu)\n",
                    (unsigned long long)ranges[i].start,
                    (unsigned long long)ranges[i].end,
                    (unsigned long long)p0,
                    (unsigned long long)p1);
                return false;
            }
        }
    }
    return true;
}

// silent variant: whether any recorded range touches a payload byte
bool
AnyRangeTouchesPayload(const RecordingStream& recorder,
                       const BuiltFile& built)
{
    const std::vector<RecordingStream::Range>& ranges = recorder.GetRanges();
    for (size_t i=0; i<ranges.size(); i++) {
        for (size_t j=0; j<built.payload_starts.size(); j++) {
            AP4_Position p0 = built.payload_starts[j];
            AP4_Position p1 = p0 + built.payload_sizes[j];
            if (ranges[i].start < p1 && ranges[i].end > p0) return true;
        }
    }
    return false;
}

} // anonymous namespace

/*----------------------------------------------------------------------
|   anchors group
+---------------------------------------------------------------------*/

// single-track reproduction of the baseline defect: tfra points at the
// second trun's second sample, which must be the next sample delivered
static int
anchors_exact_trun_sample()
{
    AP4_SampleDescription* desc = SharedDescription();
    CK(desc != NULL);

    AP4_Movie movie(1000, 0);
    CK(MakeTrack(movie, desc, TRACK_A, TS_A) != NULL);
    AP4_ContainerAtom* mvex = new AP4_ContainerAtom(AP4_ATOM_TYPE_MVEX);
    mvex->AddChild(new AP4_TrexAtom(TRACK_A, 1, DUR_A, SIZE_A, 0));
    movie.GetMoovAtom()->AddChild(mvex);

    AP4_MemoryByteStream* out = new AP4_MemoryByteStream();
    AP4_ContainerAtom moof(AP4_ATOM_TYPE_MOOF);
    moof.AddChild(new AP4_MfhdAtom(1));
    AP4_ContainerAtom* traf = new AP4_ContainerAtom(AP4_ATOM_TYPE_TRAF);
    moof.AddChild(traf);
    traf->AddChild(new AP4_TfhdAtom(
        AP4_TFHD_FLAG_DEFAULT_BASE_IS_MOOF |
        AP4_TFHD_FLAG_DEFAULT_SAMPLE_DURATION_PRESENT |
        AP4_TFHD_FLAG_DEFAULT_SAMPLE_SIZE_PRESENT |
        AP4_TFHD_FLAG_DEFAULT_SAMPLE_FLAGS_PRESENT,
        TRACK_A, 0, 0, DUR_A, SIZE_A, 0));
    traf->AddChild(new AP4_TfdtAtom(0, 0));
    AP4_TrunAtom* runs[2];
    for (int r=0; r<2; r++) {
        runs[r] = new AP4_TrunAtom(AP4_TRUN_FLAG_DATA_OFFSET_PRESENT, 0, 0);
        AP4_Array<AP4_TrunAtom::Entry> entries;
        entries.Append(AP4_TrunAtom::Entry());
        entries.Append(AP4_TrunAtom::Entry());
        CK(AP4_SUCCEEDED(runs[r]->SetEntries(entries)));
        traf->AddChild(runs[r]);
    }
    AP4_UI32 body = (AP4_UI32)moof.GetSize() + 8;
    runs[0]->SetDataOffset(body);
    runs[1]->SetDataOffset(body + 2*SIZE_A);
    CK(AP4_SUCCEEDED(moof.Write(*out)));
    CK(AP4_SUCCEEDED(out->WriteUI32(8 + 4*SIZE_A)));
    CK(AP4_SUCCEEDED(out->WriteUI32(AP4_ATOM_TYPE_MDAT)));
    for (unsigned int i=0; i<4; i++) {
        unsigned char buf[64];
        CK(SIZE_A <= sizeof(buf));
        std::memset(buf, FillByte(TRACK_A, i), SIZE_A);
        CK(AP4_SUCCEEDED(out->Write(buf, SIZE_A)));
    }
    AP4_ContainerAtom mfra(AP4_ATOM_TYPE_MFRA);
    AP4_TfraAtom* tfra = new AP4_TfraAtom(TRACK_A);
    CK(AP4_SUCCEEDED(tfra->AddEntry(30, 0, 1, 2, 2)));
    mfra.AddChild(tfra);
    mfra.AddChild(new AP4_MfroAtom((AP4_UI32)mfra.GetSize()+16));
    CK(AP4_SUCCEEDED(mfra.Write(*out)));
    CK(AP4_SUCCEEDED(out->Seek(0)));

    {
        AP4_LinearReader reader(movie, out);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        AP4_UI32 actual = 0;
        CK(AP4_SUCCEEDED(reader.SeekTo(30, &actual)));
        CK(actual == 30);

        AP4_Sample sample;
        AP4_DataBuffer data;
        CK(AP4_SUCCEEDED(reader.ReadNextSample(TRACK_A, sample, data)));
        CK(sample.GetDts() == 30);           // not the first traf sample
        CK(sample.GetDuration() == DUR_A);
        CK(sample.GetDescriptionIndex() == 0);
        CK(data.GetDataSize() == SIZE_A);
        CK(data.GetData()[0] == FillByte(TRACK_A, 3));
        // anchor was the last sample of this fragment: next read is EOS
        CK(ExpectEos(reader));
    }
    out->Release();
    return true;
}

// two tracks, different tfra lengths, timebases and anchor fragments;
// a middle fragment lacks track B; later traf omits tfdt
static int
anchors_dual_track()
{
    BuiltFile* built = BuildStandardFile();
    CK(built != NULL);
    std::vector<AP4_Position> moofs = FindMoofOffsets(*built->stream);
    CK(moofs.size() == 3);

    AP4_TfraAtom::Entry a_entries[3] = {
        AP4_TfraAtom::Entry(0,  moofs[0], 1, 1, 1),
        AP4_TfraAtom::Entry(30, moofs[0], 1, 2, 2),
        AP4_TfraAtom::Entry(50, moofs[1], 1, 1, 2)
    };
    AP4_TfraAtom::Entry b_entries[2] = {
        AP4_TfraAtom::Entry(0,  moofs[0], 2, 1, 1),
        AP4_TfraAtom::Entry(15, moofs[2], 2, 1, 1)
    };
    CK(AppendAtomMfra(*built, a_entries, 3, b_entries, 2));

    std::vector<ExpectedSample> expected = BuildExpectations();
    {
        AP4_LinearReader reader(*built->movie, built->stream);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));

        AP4_UI32 actual = 0;
        CK(AP4_SUCCEEDED(reader.SeekTo(30, &actual)));
        CK(actual == 30);

        // A dts30 (frag0), A 40,50 (frag1), A 60,70 (frag2, no tfdt),
        // B only from frag2: dts15,20 (its frag0 samples stay gated).
        // global storage indices: A 30..70 are 3,6,7,8,9; B 15,20 are 10,11
        std::vector<size_t> indices;
        static const size_t a_post[] = { 3, 6, 7, 8, 9 };
        for (size_t k=0; k<sizeof(a_post)/sizeof(a_post[0]); k++) {
            indices.push_back(a_post[k]);
        }
        indices.push_back(10);
        indices.push_back(11);
        CK(ReadByIndices(reader, *built, expected, indices));
        CK(ExpectEos(reader));
    }
    ReleaseBuiltFile(built);
    return true;
}

// seek, read part, seek again: previously queued samples must not
// resurface, and delivery restarts at the new anchors
static int
anchors_reseek()
{
    BuiltFile* built = BuildStandardFile();
    CK(built != NULL);
    std::vector<AP4_Position> moofs = FindMoofOffsets(*built->stream);
    CK(moofs.size() == 3);

    AP4_TfraAtom::Entry a_entries[2] = {
        AP4_TfraAtom::Entry(0,  moofs[0], 1, 1, 1),
        AP4_TfraAtom::Entry(30, moofs[0], 1, 2, 2)
    };
    AP4_TfraAtom::Entry b_entries[2] = {
        AP4_TfraAtom::Entry(0,  moofs[0], 2, 1, 1),
        AP4_TfraAtom::Entry(15, moofs[2], 2, 1, 1)
    };
    CK(AppendAtomMfra(*built, a_entries, 2, b_entries, 2));

    std::vector<ExpectedSample> expected = BuildExpectations();
    {
        AP4_LinearReader reader(*built->movie, built->stream);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));

        AP4_UI32 actual = 0;
        CK(AP4_SUCCEEDED(reader.SeekTo(30, &actual)));

        AP4_Sample s;
        AP4_DataBuffer d;
        AP4_UI32 tid = 0;
        CK(AP4_SUCCEEDED(reader.ReadNextSample(s, d, tid)));
        CK(tid == TRACK_A && s.GetDts() == 30);
        CK(AP4_SUCCEEDED(reader.ReadNextSample(s, d, tid)));
        CK(tid == TRACK_A && s.GetDts() == 40);

        // re-seek to time 0: queued dts 50+ samples must be discarded,
        // next sample must be A dts 0
        CK(AP4_SUCCEEDED(reader.SeekTo(0, &actual)));
        CK(actual == 0);
        CK(AP4_SUCCEEDED(reader.ReadNextSample(s, d, tid)));
        CK(tid == TRACK_A && s.GetDts() == 0);
        CK(d.GetData()[0] == FillByte(TRACK_A, 0));

        // continuous delivery from the anchors, full storage order
        std::vector<size_t> rest;
        for (size_t i=1; i<expected.size(); i++) rest.push_back(i);
        CK(ReadByIndices(reader, *built, expected, rest));

        // seek forward again after draining the file
        CK(AP4_SUCCEEDED(reader.SeekTo(30, &actual)));
        CK(AP4_SUCCEEDED(reader.ReadNextSample(s, d, tid)));
        CK(tid == TRACK_A && s.GetDts() == 30);
    }
    ReleaseBuiltFile(built);
    return true;
}

// equal times: the last tfra entry with that time must win
static int
anchors_same_time_last_wins()
{
    AP4_SampleDescription* desc = SharedDescription();
    CK(desc != NULL);

    AP4_Movie movie(1000, 0);
    CK(MakeTrack(movie, desc, TRACK_A, TS_A) != NULL);
    AP4_ContainerAtom* mvex = new AP4_ContainerAtom(AP4_ATOM_TYPE_MVEX);
    mvex->AddChild(new AP4_TrexAtom(TRACK_A, 1, DUR_A, SIZE_A, 0));
    movie.GetMoovAtom()->AddChild(mvex);

    AP4_MemoryByteStream* out = new AP4_MemoryByteStream();
    BuiltFile tmp;
    SampleCounters counters;
    FragmentSpec f0 = { true, false, true, false, 2, 2, 0, 0, 0, false };
    CK(BuildFragment(*out, f0, 1, counters, tmp));
    std::vector<AP4_Position> moofs = FindMoofOffsets(*out);
    CK(moofs.size() == 1);

    AP4_ContainerAtom mfra(AP4_ATOM_TYPE_MFRA);
    AP4_TfraAtom* tfra = new AP4_TfraAtom(TRACK_A);
    // two entries at the same time; the later table entry points deeper
    CK(AP4_SUCCEEDED(tfra->AddEntry(10, moofs[0], 1, 1, 2)));
    CK(AP4_SUCCEEDED(tfra->AddEntry(10, moofs[0], 1, 2, 1)));
    mfra.AddChild(tfra);
    mfra.AddChild(new AP4_MfroAtom((AP4_UI32)mfra.GetSize()+16));
    CK(SeekToEnd(*out));
    CK(AP4_SUCCEEDED(mfra.Write(*out)));
    CK(AP4_SUCCEEDED(out->Seek(0)));

    {
        AP4_LinearReader reader(movie, out);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        AP4_UI32 actual = 0;
        CK(AP4_SUCCEEDED(reader.SeekTo(10, &actual)));
        CK(actual == 10);
        AP4_Sample s;
        AP4_DataBuffer d;
        CK(AP4_SUCCEEDED(reader.ReadNextSample(TRACK_A, s, d)));
        // trun 2 sample 1 is global index 2, dts 20
        CK(s.GetDts() == 20);
    }
    out->Release();
    return true;
}

// a tfdt anchor fragment with a skipped prefix, immediately followed by
// a fragment that omits tfdt: the skipped prefix still belongs to the
// anchor fragment's decode time, so the next fragment's clock must not
// start early
static bool
anchors_no_tfdt_clock_continuation()
{
    AP4_SampleDescription* desc = SharedDescription();
    CK(desc != NULL);

    AP4_Movie movie(1000, 0);
    CK(MakeTrack(movie, desc, TRACK_A, TS_A) != NULL);
    AP4_ContainerAtom* mvex = new AP4_ContainerAtom(AP4_ATOM_TYPE_MVEX);
    mvex->AddChild(new AP4_TrexAtom(TRACK_A, 1, DUR_A, SIZE_A, 0));
    movie.GetMoovAtom()->AddChild(mvex);

    AP4_MemoryByteStream* out = new AP4_MemoryByteStream();
    BuiltFile tmp;
    SampleCounters counters;
    // fragment 0: tfdt=0, two truns of two samples -> dts 0,10,20,30
    FragmentSpec f0 = { true, false, true, false, 2, 2, 0, 0, 0, false };
    CK(BuildFragment(*out, f0, 1, counters, tmp));
    // fragment 1: no tfdt, one trun of two samples -> must inherit dts 40,50
    FragmentSpec f1 = { true, false, false, false, 1, 2, 0, 0, 0, false };
    CK(BuildFragment(*out, f1, 2, counters, tmp));
    std::vector<AP4_Position> moofs = FindMoofOffsets(*out);
    CK(moofs.size() == 2);

    AP4_ContainerAtom mfra(AP4_ATOM_TYPE_MFRA);
    AP4_TfraAtom* tfra = new AP4_TfraAtom(TRACK_A);
    // anchor at trun 2 sample 2: skip the first three samples of frag 0
    CK(AP4_SUCCEEDED(tfra->AddEntry(30, moofs[0], 1, 2, 2)));
    mfra.AddChild(tfra);
    mfra.AddChild(new AP4_MfroAtom((AP4_UI32)mfra.GetSize()+16));
    CK(SeekToEnd(*out));
    CK(AP4_SUCCEEDED(mfra.Write(*out)));
    CK(AP4_SUCCEEDED(out->Seek(0)));

    {
        AP4_LinearReader reader(movie, out);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        AP4_UI32 actual = 0;
        CK(AP4_SUCCEEDED(reader.SeekTo(30, &actual)));

        AP4_Sample s;
        AP4_DataBuffer d;
        CK(AP4_SUCCEEDED(reader.ReadNextSample(TRACK_A, s, d)));
        CK(s.GetDts() == 30); // the exact anchor sample
        // the no-tfdt fragment inherits the clock after the full prefix:
        // 40 and 50, never 0/10 or 10/20
        CK(AP4_SUCCEEDED(reader.ReadNextSample(TRACK_A, s, d)));
        CK(s.GetDts() == 40);
        CK(AP4_SUCCEEDED(reader.ReadNextSample(TRACK_A, s, d)));
        CK(s.GetDts() == 50);
        CK(ExpectEos(reader));
    }
    out->Release();
    return true;
}

// actual_time_ms is the floored millisecond value of the selected tfra
// entry time, never a rounded-up display time
static bool
anchors_actual_time_floored()
{
    AP4_SampleDescription* desc = SharedDescription();
    CK(desc != NULL);

    const AP4_UI32 TS = 1001; // 30 units -> 29.97... ms, must floor to 29
    AP4_Movie movie(1000, 0);
    CK(MakeTrack(movie, desc, TRACK_A, TS) != NULL);
    AP4_ContainerAtom* mvex = new AP4_ContainerAtom(AP4_ATOM_TYPE_MVEX);
    mvex->AddChild(new AP4_TrexAtom(TRACK_A, 1, 1, SIZE_A, 0));
    movie.GetMoovAtom()->AddChild(mvex);

    AP4_MemoryByteStream* out = new AP4_MemoryByteStream();
    BuiltFile tmp;
    SampleCounters counters;
    FragmentSpec f0 = { true, false, true, false, 1, 1, 0, 0, 0, false };
    CK(BuildFragment(*out, f0, 1, counters, tmp));
    std::vector<AP4_Position> moofs = FindMoofOffsets(*out);
    CK(moofs.size() == 1);

    AP4_ContainerAtom mfra(AP4_ATOM_TYPE_MFRA);
    AP4_TfraAtom* tfra = new AP4_TfraAtom(TRACK_A);
    CK(AP4_SUCCEEDED(tfra->AddEntry(30, moofs[0], 1, 1, 1)));
    mfra.AddChild(tfra);
    mfra.AddChild(new AP4_MfroAtom((AP4_UI32)mfra.GetSize()+16));
    CK(SeekToEnd(*out));
    CK(AP4_SUCCEEDED(mfra.Write(*out)));
    CK(AP4_SUCCEEDED(out->Seek(0)));

    {
        AP4_LinearReader reader(movie, out);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        AP4_UI32 actual = 0;
        // request well above the only entry so it is selected
        CK(AP4_SUCCEEDED(reader.SeekTo(1000, &actual)));
        CK(actual == 29); // floor(30*1000/1001) = floor(29.97)
        AP4_Sample s;
        AP4_DataBuffer d;
        CK(AP4_SUCCEEDED(reader.ReadNextSample(TRACK_A, s, d)));
        CK(s.GetDts() == 0); // DTS comes from tfdt/trun, not the tfra time
    }
    out->Release();
    return true;
}

// actual_time_ms is the earliest selected entry time across tracks with
// different time bases, independent of the physical fragment order
static bool
anchors_actual_time_earliest_across_tracks()
{
    BuiltFile* built = BuildStandardFile();
    CK(built != NULL);
    std::vector<AP4_Position> moofs = FindMoofOffsets(*built->stream);
    CK(moofs.size() == 3);

    // track A (TS 1000) anchors at 20 ms; track B (TS 500) at 5 units =
    // 10 ms. Both anchors are in the first moof but different traf.
    AP4_TfraAtom::Entry a_entries[1] = {
        AP4_TfraAtom::Entry(20, moofs[0], 1, 1, 1)
    };
    AP4_TfraAtom::Entry b_entries[1] = {
        AP4_TfraAtom::Entry(5, moofs[0], 2, 1, 1)
    };
    CK(AppendAtomMfra(*built, a_entries, 1, b_entries, 1));

    std::vector<ExpectedSample> expected = BuildExpectations();
    {
        AP4_LinearReader reader(*built->movie, built->stream);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));
        AP4_UI32 actual = 0;
        CK(AP4_SUCCEEDED(reader.SeekTo(100, &actual)));
        // earliest of A's 20 ms and B's 10 ms
        CK(actual == 10);

        // both anchors sit in the first moof, so delivery runs the whole
        // file in storage order from the first sample of each track
        std::vector<size_t> all;
        for (size_t i=0; i<expected.size(); i++) all.push_back(i);
        CK(ReadByIndices(reader, *built, expected, all));
        CK(ExpectEos(reader));
    }
    ReleaseBuiltFile(built);
    return true;
}

// control file whose mfra is serialized byte by byte (no AP4_TfraAtom),
// covering tfra v1 (64-bit time/offset, 1-byte numbers) for track A and
// v0 (32-bit, 2-byte numbers) for track B
static int
anchors_handwritten_tfra()
{
    BuiltFile* built = BuildStandardFile();
    CK(built != NULL);
    std::vector<AP4_Position> moofs = FindMoofOffsets(*built->stream);
    CK(moofs.size() == 3);

    struct RawEntry {
        AP4_UI64 time;
        AP4_UI64 moof;
        AP4_UI32 traf, trun, sample;
    };
    RawEntry a_entries[3] = {
        { 0,  moofs[0], 1, 1, 1 },
        { 30, moofs[0], 1, 2, 2 },
        { 50, moofs[1], 1, 1, 2 }
    };
    RawEntry b_entries[2] = {
        { 0,  moofs[0], 2, 1, 1 },
        { 15, moofs[2], 2, 1, 1 }
    };

    const AP4_UI32 tfra_a_size = 12 + 12 + (AP4_UI32)(3 * (16 + 3));
    const AP4_UI32 tfra_b_size = 12 + 12 + (AP4_UI32)(2 * (8 + 6));
    const AP4_UI32 mfra_size = 8 + tfra_a_size + tfra_b_size + 16;

    AP4_MemoryByteStream& out = *built->stream;
    CK(SeekToEnd(out));
    CK(AP4_SUCCEEDED(out.WriteUI32(mfra_size)));
    CK(AP4_SUCCEEDED(out.WriteUI32(AP4_ATOM_TYPE_MFRA)));
    // tfra v1, length sizes all 0
    CK(AP4_SUCCEEDED(out.WriteUI32(tfra_a_size)));
    CK(AP4_SUCCEEDED(out.WriteUI32(AP4_ATOM_TYPE_TFRA)));
    CK(AP4_SUCCEEDED(out.WriteUI08(1)));
    CK(AP4_SUCCEEDED(out.WriteUI24(0)));
    CK(AP4_SUCCEEDED(out.WriteUI32(TRACK_A)));
    CK(AP4_SUCCEEDED(out.WriteUI32(0)));
    CK(AP4_SUCCEEDED(out.WriteUI32(3)));
    for (int i=0; i<3; i++) {
        CK(AP4_SUCCEEDED(out.WriteUI64(a_entries[i].time)));
        CK(AP4_SUCCEEDED(out.WriteUI64(a_entries[i].moof)));
        CK(AP4_SUCCEEDED(out.WriteUI08((AP4_UI08)a_entries[i].traf)));
        CK(AP4_SUCCEEDED(out.WriteUI08((AP4_UI08)a_entries[i].trun)));
        CK(AP4_SUCCEEDED(out.WriteUI08((AP4_UI08)a_entries[i].sample)));
    }
    // tfra v0, length sizes all 1
    CK(AP4_SUCCEEDED(out.WriteUI32(tfra_b_size)));
    CK(AP4_SUCCEEDED(out.WriteUI32(AP4_ATOM_TYPE_TFRA)));
    CK(AP4_SUCCEEDED(out.WriteUI08(0)));
    CK(AP4_SUCCEEDED(out.WriteUI24(0)));
    CK(AP4_SUCCEEDED(out.WriteUI32(TRACK_B)));
    CK(AP4_SUCCEEDED(out.WriteUI32(0x15))); // 1,1,1
    CK(AP4_SUCCEEDED(out.WriteUI32(2)));
    for (int i=0; i<2; i++) {
        CK(AP4_SUCCEEDED(out.WriteUI32((AP4_UI32)b_entries[i].time)));
        CK(AP4_SUCCEEDED(out.WriteUI32((AP4_UI32)b_entries[i].moof)));
        CK(AP4_SUCCEEDED(out.WriteUI16((AP4_UI16)b_entries[i].traf)));
        CK(AP4_SUCCEEDED(out.WriteUI16((AP4_UI16)b_entries[i].trun)));
        CK(AP4_SUCCEEDED(out.WriteUI16((AP4_UI16)b_entries[i].sample)));
    }
    // mfro
    CK(AP4_SUCCEEDED(out.WriteUI32(16)));
    CK(AP4_SUCCEEDED(out.WriteUI32(AP4_ATOM_TYPE_MFRO)));
    CK(AP4_SUCCEEDED(out.WriteUI08(0)));
    CK(AP4_SUCCEEDED(out.WriteUI24(0)));
    CK(AP4_SUCCEEDED(out.WriteUI32(mfra_size)));
    CK(AP4_SUCCEEDED(out.Seek(0)));

    std::vector<ExpectedSample> expected = BuildExpectations();
    {
        AP4_LinearReader reader(*built->movie, &out);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));
        AP4_UI32 actual = 0;
        CK(AP4_SUCCEEDED(reader.SeekTo(30, &actual)));
        CK(actual == 30);
        std::vector<size_t> indices;
        static const size_t a_post[] = { 3, 6, 7, 8, 9 };
        for (size_t k=0; k<sizeof(a_post)/sizeof(a_post[0]); k++) {
            indices.push_back(a_post[k]);
        }
        indices.push_back(10);
        indices.push_back(11);
        CK(ReadByIndices(reader, *built, expected, indices));
        CK(ExpectEos(reader));
    }
    ReleaseBuiltFile(built);
    return true;
}

/*----------------------------------------------------------------------
|   gating group
+---------------------------------------------------------------------*/

// build a one-fragment two-traf file (traf 1 = track A, traf 2 = B),
// append an mfra with one track A entry of the given coordinates, and
// return the SeekTo result
static bool
SeekWithCoordinate(AP4_UI32    traf,
                   AP4_UI32    trun,
                   AP4_UI32    sample,
                   AP4_UI64    moof_override,
                   AP4_Result& seek_result)
{
    AP4_SampleDescription* desc = SharedDescription();
    CK(desc != NULL);

    AP4_Movie* movie = new AP4_Movie(1000, 0);
    CK(MakeTrack(*movie, desc, TRACK_A, TS_A) != NULL);
    CK(MakeTrack(*movie, desc, TRACK_B, TS_B) != NULL);
    AP4_ContainerAtom* mvex = new AP4_ContainerAtom(AP4_ATOM_TYPE_MVEX);
    mvex->AddChild(new AP4_TrexAtom(TRACK_A, 1, DUR_A, SIZE_A, 0));
    mvex->AddChild(new AP4_TrexAtom(TRACK_B, 1, DUR_B, SIZE_B, 0));
    movie->GetMoovAtom()->AddChild(mvex);

    AP4_MemoryByteStream* out = new AP4_MemoryByteStream();
    BuiltFile tmp;
    SampleCounters counters;
    FragmentSpec f0 = { true, true, true, true, 1, 2, 2, 0, 0, false };
    CK(BuildFragment(*out, f0, 1, counters, tmp));
    std::vector<AP4_Position> moofs = FindMoofOffsets(*out);
    CK(moofs.size() == 1);
    AP4_UI64 moof = (moof_override == 0) ? moofs[0] : moof_override;

    AP4_ContainerAtom mfra(AP4_ATOM_TYPE_MFRA);
    AP4_TfraAtom* tfra_a = new AP4_TfraAtom(TRACK_A);
    CK(AP4_SUCCEEDED(tfra_a->AddEntry(0, moof, traf, trun, sample)));
    mfra.AddChild(tfra_a);
    AP4_TfraAtom* tfra_b = new AP4_TfraAtom(TRACK_B);
    CK(AP4_SUCCEEDED(tfra_b->AddEntry(0, moofs[0], 2, 1, 1)));
    mfra.AddChild(tfra_b);
    mfra.AddChild(new AP4_MfroAtom((AP4_UI32)mfra.GetSize()+16));
    CK(SeekToEnd(*out));
    CK(AP4_SUCCEEDED(mfra.Write(*out)));
    CK(AP4_SUCCEEDED(out->Seek(0)));

    {
        AP4_LinearReader reader(*movie, out);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));
        AP4_UI32 actual = 0;
        seek_result = reader.SeekTo(0, &actual);
    }
    out->Release();
    delete movie;
    return true;
}

static int
gating_zero_coordinates()
{
    AP4_Result r = AP4_SUCCESS;
    CK(SeekWithCoordinate(0, 1, 1, 0, r) && AP4_FAILED(r));
    CK(SeekWithCoordinate(1, 0, 1, 0, r) && AP4_FAILED(r));
    CK(SeekWithCoordinate(1, 1, 0, 0, r) && AP4_FAILED(r));
    return true;
}

static int
gating_out_of_range()
{
    AP4_Result r = AP4_SUCCESS;
    // the traf has a single trun of two samples: trun 9 does not exist
    CK(SeekWithCoordinate(1, 9, 1, 0, r) && AP4_FAILED(r));
    // sample 9 in trun 1 does not exist
    CK(SeekWithCoordinate(1, 1, 9, 0, r) && AP4_FAILED(r));
    // moof offset past the end of the stream
    CK(SeekWithCoordinate(1, 1, 1, 999999999ULL, r) && AP4_FAILED(r));
    return true;
}

static int
gating_foreign_traf()
{
    AP4_Result r = AP4_SUCCESS;
    // track A's tfra names traf 2, which belongs to track B
    CK(SeekWithCoordinate(2, 1, 1, 0, r) && AP4_FAILED(r));
    return true;
}

static int
gating_missing_index_and_predecessor()
{
    BuiltFile* built = BuildStandardFile();
    CK(built != NULL);
    std::vector<AP4_Position> moofs = FindMoofOffsets(*built->stream);
    CK(moofs.size() == 3);

    // mfra with a tfra for A only
    AP4_TfraAtom::Entry a_entries[1] = {
        AP4_TfraAtom::Entry(30, moofs[0], 1, 2, 2)
    };
    CK(AppendAtomMfra(*built, a_entries, 1, NULL, 0));

    {
        AP4_LinearReader reader(*built->movie, built->stream);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));
        AP4_UI32 actual = 0;
        // B has no index: seek cannot succeed
        CK(AP4_FAILED(reader.SeekTo(30, &actual)));

        // with only A enabled, a time before its first entry has no
        // time predecessor
        AP4_LinearReader reader_a(*built->movie, built->stream);
        CK(AP4_SUCCEEDED(reader_a.EnableTrack(TRACK_A)));
        CK(AP4_FAILED(reader_a.SeekTo(5, &actual)));

        // B is not enabled, so its missing tfra must not be required:
        // enabling only A, the seek succeeds and lands on A's anchor
        AP4_LinearReader reader_ok(*built->movie, built->stream);
        CK(AP4_SUCCEEDED(reader_ok.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader_ok.SeekTo(30, &actual)));
        CK(actual == 30);
        AP4_Sample a_sample;
        AP4_DataBuffer a_data;
        CK(AP4_SUCCEEDED(reader_ok.ReadNextSample(TRACK_A, a_sample, a_data)));
        CK(a_sample.GetDts() == 30);

        // after a failed seek, normal sequential reading still works
        std::vector<ExpectedSample> expected = BuildExpectations();
        std::vector<size_t> all;
        for (size_t i=0; i<expected.size(); i++) all.push_back(i);
        CK(ReadByIndices(reader, *built, expected, all));
    }
    ReleaseBuiltFile(built);
    return true;
}

/*----------------------------------------------------------------------
|   compat group
+---------------------------------------------------------------------*/

// plain sequential reading without any seek still works
static int
compat_sequential()
{
    BuiltFile* built = BuildStandardFile();
    CK(built != NULL);
    std::vector<AP4_Position> moofs = FindMoofOffsets(*built->stream);
    CK(moofs.size() == 3);
    AP4_TfraAtom::Entry a_entries[1] = {
        AP4_TfraAtom::Entry(0, moofs[0], 1, 1, 1)
    };
    AP4_TfraAtom::Entry b_entries[1] = {
        AP4_TfraAtom::Entry(0, moofs[0], 2, 1, 1)
    };
    CK(AppendAtomMfra(*built, a_entries, 1, b_entries, 1));

    std::vector<ExpectedSample> expected = BuildExpectations();
    {
        AP4_LinearReader reader(*built->movie, built->stream);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));
        std::vector<size_t> all;
        for (size_t i=0; i<expected.size(); i++) all.push_back(i);
        CK(ReadByIndices(reader, *built, expected, all));
        CK(ExpectEos(reader));
    }
    ReleaseBuiltFile(built);
    return true;
}

// no mfra: SeekTo is unsupported but sequential reads are unaffected
static int
compat_no_mfra()
{
    BuiltFile* built = BuildStandardFile();
    CK(built != NULL);
    std::vector<ExpectedSample> expected = BuildExpectations();
    {
        AP4_LinearReader reader(*built->movie, built->stream);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));
        AP4_UI32 actual = 0;
        CK(reader.SeekTo(30, &actual) == AP4_ERROR_NOT_SUPPORTED);
        std::vector<size_t> all;
        for (size_t i=0; i<expected.size(); i++) all.push_back(i);
        CK(ReadByIndices(reader, *built, expected, all));
        CK(ExpectEos(reader));
    }
    ReleaseBuiltFile(built);
    return true;
}

// all three read entry points share one positioning state, and the
// seek itself never reads mdat payload bytes
static int
compat_shared_state_and_no_payload_read()
{
    BuiltFile* built = BuildStandardFile();
    CK(built != NULL);
    std::vector<AP4_Position> moofs = FindMoofOffsets(*built->stream);
    CK(moofs.size() == 3);
    AP4_TfraAtom::Entry a_entries[1] = {
        AP4_TfraAtom::Entry(30, moofs[0], 1, 2, 2)
    };
    AP4_TfraAtom::Entry b_entries[1] = {
        AP4_TfraAtom::Entry(15, moofs[2], 2, 1, 1)
    };
    CK(AppendAtomMfra(*built, a_entries, 1, b_entries, 1));

    RecordingStream* recorder = new RecordingStream(built->stream);
    {
        AP4_LinearReader reader(*built->movie, recorder);
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_A)));
        CK(AP4_SUCCEEDED(reader.EnableTrack(TRACK_B)));

        AP4_UI32 actual = 0;
        CK(AP4_SUCCEEDED(reader.SeekTo(30, &actual)));
        // index/box-header reads performed by the seek must not touch any
        // mdat payload region
        CK(RangesAvoidPayloads(*recorder, *built));

        // GetNextSample (no data) consumes the shared position just like
        // a normal read
        AP4_Sample meta;
        AP4_UI32 tid = 0;
        CK(AP4_SUCCEEDED(reader.GetNextSample(meta, tid)));
        CK(tid == TRACK_A && meta.GetDts() == 30);
        CK(meta.GetOffset() == built->payload_starts[3]);

        // per-track ReadNextSample must return the FOLLOWING sample,
        // proving GetNextSample left no duplicate behind. dts40 is A's
        // first fragment-1 sample: global storage index 6
        AP4_Sample s;
        AP4_DataBuffer d;
        CK(AP4_SUCCEEDED(reader.ReadNextSample(TRACK_A, s, d)));
        CK(s.GetDts() == 40);
        CK(s.GetOffset() == built->payload_starts[6]);

        // any-track ReadNextSample continues from the same state
        CK(AP4_SUCCEEDED(reader.ReadNextSample(s, d, tid)));
        CK(tid == TRACK_A && s.GetDts() == 50);
        CK(s.GetOffset() == built->payload_starts[7]);

        // payload bytes were only read after the seek, through the reader
        CK(recorder->GetRanges().size() > 0);
        CK(AnyRangeTouchesPayload(*recorder, *built));
    }
    recorder->Release();
    ReleaseBuiltFile(built);
    return true;
}

/*----------------------------------------------------------------------
|   registration
+---------------------------------------------------------------------*/
static int run_anchors_exact_trun_sample()         { TASK_CHECK(anchors_exact_trun_sample());         return 0; }
static int run_anchors_dual_track_anchors()        { TASK_CHECK(anchors_dual_track());                return 0; }
static int run_anchors_reseek_after_partial_read() { TASK_CHECK(anchors_reseek());                    return 0; }
static int run_anchors_same_time_last_wins()       { TASK_CHECK(anchors_same_time_last_wins());       return 0; }
static int run_anchors_no_tfdt_clock()             { TASK_CHECK(anchors_no_tfdt_clock_continuation()); return 0; }
static int run_anchors_actual_time_floored()       { TASK_CHECK(anchors_actual_time_floored());        return 0; }
static int run_anchors_actual_time_earliest()      { TASK_CHECK(anchors_actual_time_earliest_across_tracks()); return 0; }
static int run_anchors_handwritten_tfra_control()  { TASK_CHECK(anchors_handwritten_tfra());          return 0; }
static int run_gating_zero_coordinates()           { TASK_CHECK(gating_zero_coordinates());           return 0; }
static int run_gating_out_of_range_coordinates()   { TASK_CHECK(gating_out_of_range());               return 0; }
static int run_gating_foreign_traf_coordinate()    { TASK_CHECK(gating_foreign_traf());               return 0; }
static int run_gating_missing_index_predecessor()  { TASK_CHECK(gating_missing_index_and_predecessor()); return 0; }
static int run_compat_sequential_without_seek()    { TASK_CHECK(compat_sequential());                 return 0; }
static int run_compat_no_mfra_behavior()           { TASK_CHECK(compat_no_mfra());                    return 0; }
static int run_compat_shared_state_no_payload()    { TASK_CHECK(compat_shared_state_and_no_payload_read()); return 0; }

const struct task_case task_cases[] = {
    { "anchors", "exact_trun_sample",         run_anchors_exact_trun_sample },
    { "anchors", "dual_track_anchors",        run_anchors_dual_track_anchors },
    { "anchors", "reseek_after_partial_read", run_anchors_reseek_after_partial_read },
    { "anchors", "same_time_last_wins",       run_anchors_same_time_last_wins },
    { "anchors", "no_tfdt_clock_continuation", run_anchors_no_tfdt_clock },
    { "anchors", "actual_time_floored",        run_anchors_actual_time_floored },
    { "anchors", "actual_time_earliest_across_tracks", run_anchors_actual_time_earliest },
    { "anchors", "handwritten_tfra_control",  run_anchors_handwritten_tfra_control },
    { "gating",  "zero_coordinates",          run_gating_zero_coordinates },
    { "gating",  "out_of_range_coordinates",  run_gating_out_of_range_coordinates },
    { "gating",  "foreign_traf_coordinate",   run_gating_foreign_traf_coordinate },
    { "gating",  "missing_index_predecessor", run_gating_missing_index_predecessor },
    { "compat",  "sequential_without_seek",   run_compat_sequential_without_seek },
    { "compat",  "no_mfra_behavior",          run_compat_no_mfra_behavior },
    { "compat",  "shared_state_no_payload",   run_compat_shared_state_no_payload },
    { NULL, NULL, NULL }
};

const size_t task_case_count =
    sizeof(task_cases)/sizeof(task_cases[0]) - 1;
