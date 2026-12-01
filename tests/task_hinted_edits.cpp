//
// tests/task_hinted_edits.cpp
//
// Task tests for MP4CopyHintedTrack(): edit-list driven hinted track
// pair copying with per-occurrence sample reference remapping.
//
// Registered groups (see task_support/driver.c):
//   occurrence     - rich reordered/duplicated edits, example pipeline,
//                    avc1 config, 16-bit sequence wrap, pre-existing tracks
//   clock          - exact integer time-base conversions (no ms rounding)
//   reject_compat  - preflight rejection (bad refs, unsupported hints,
//                    non-divisible clocks, all-blank input, bad args) and
//                    the legacy MP4CopyTrack/MP4CloneTrack paths
//

#include "task_support/check.h"

#include <mp4v2/mp4v2.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

// ---------------------------------------------------------------------------
// Temporary directory and example binary discovery
// ---------------------------------------------------------------------------

static std::string g_testDir;

static const char* testDir()
{
    if (!g_testDir.empty())
        return g_testDir.c_str();

    const char* tmp = std::getenv("TMPDIR");
    std::string base = (tmp != NULL && tmp[0] != '\0') ? std::string(tmp)
                                                       : std::string(".task-build");
    std::string tmpl = base + "/task-hinted-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');

    char* made = mkdtemp(buf.data());
    if (made != NULL) {
        g_testDir = made;
    } else {
        (void)mkdir(".task-build", 0755);
        g_testDir = ".task-build/task-hinted-tests";
        (void)mkdir(g_testDir.c_str(), 0755);
    }
    return g_testDir.c_str();
}

static std::string testPath(const char* name)
{
    return std::string(testDir()) + "/" + name;
}

static std::string findExampleBin()
{
    if (const char* env = std::getenv("TASK_EXAMPLE_BIN")) {
        if (access(env, X_OK) == 0)
            return env;
    }

    std::vector<std::string> candidates;

#if defined(__APPLE__)
    uint32_t size = 0;
    if (_NSGetExecutablePath(NULL, &size) == -1 && size > 0) {
        std::vector<char> exeBuf(size);
        if (_NSGetExecutablePath(exeBuf.data(), &size) == 0) {
            std::string exe(exeBuf.data());
            size_t slash = exe.find_last_of('/');
            if (slash != std::string::npos)
                candidates.push_back(exe.substr(0, slash) + "/example");
        }
    }
#elif defined(__linux__)
    char exeBuf[4096];
    ssize_t n = ::readlink("/proc/self/exe", exeBuf, sizeof(exeBuf) - 1);
    if (n > 0) {
        exeBuf[n] = '\0';
        std::string exe(exeBuf);
        size_t slash = exe.find_last_of('/');
        if (slash != std::string::npos)
            candidates.push_back(exe.substr(0, slash) + "/example");
    }
#endif

    candidates.push_back(".task-build/example");

    for (size_t i = 0; i < candidates.size(); ++i) {
        if (access(candidates[i].c_str(), X_OK) == 0)
            return candidates[i];
    }
    return std::string();
}

static std::string shellQuote(const std::string& s)
{
    std::string out = "'";
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\'')
            out += "'\\''";
        else
            out.push_back(s[i]);
    }
    out += "'";
    return out;
}

static bool runExample(const std::string& input, const std::string& output)
{
    std::string bin = findExampleBin();
    if (bin.empty()) {
        std::fprintf(stderr, "task test: example binary not found\n");
        return false;
    }
    std::string cmd = shellQuote(bin) + " " + shellQuote(input) + " " +
                      shellQuote(output) + " >/dev/null 2>&1";
    int status = std::system(cmd.c_str());
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// ---------------------------------------------------------------------------
// Minimal RTP hint sample blob builder (matches src/rtphint.cpp layout)
// ---------------------------------------------------------------------------

struct HintInstr {
    int type;                 // 0 null, 1 immediate, 2 sample
    std::vector<uint8_t> imm;
    uint8_t  refIdx;
    uint16_t length;
    uint32_t sampleNumber;
    uint32_t sampleOffset;
    uint16_t bytesPerBlock;
    uint16_t samplesPerBlock;
    std::vector<uint8_t> embedded; // appended trailing bytes for refIdx 255
    std::vector<uint8_t> raw;       // if non-empty, emitted verbatim (custom)

    HintInstr()
        : type(2), refIdx(0), length(0), sampleNumber(0), sampleOffset(0),
          bytesPerBlock(1), samplesPerBlock(1) {}
};

struct HintPacket {
    int32_t xmit;
    bool    marker;
    uint8_t payloadType;
    std::vector<HintInstr> instrs;

    HintPacket() : xmit(0), marker(false), payloadType(96) {}
};

static HintInstr makeNullInstr()
{
    HintInstr in;
    in.type = 0;
    return in;
}

static HintInstr makeImmediate(const uint8_t* data, uint32_t n)
{
    HintInstr in;
    in.type = 1;
    in.imm.assign(data, data + n);
    return in;
}

static HintInstr makeMediaRef(uint32_t sampleId, uint32_t offset,
                              uint16_t length)
{
    HintInstr in;
    in.type = 2;
    in.refIdx = 0;
    in.sampleNumber = sampleId;
    in.sampleOffset = offset;
    in.length = length;
    return in;
}

static HintInstr makeSelfEmbed(uint32_t hintSampleId,
                               const uint8_t* data, uint32_t n)
{
    HintInstr in;
    in.type = 2;
    in.refIdx = 0xFF;
    in.sampleNumber = hintSampleId;
    in.length = static_cast<uint16_t>(n);
    in.sampleOffset = 0;
    in.embedded.assign(data, data + n);
    return in;
}

class BlobWriter {
public:
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { u8(static_cast<uint8_t>(v >> 8));
                          u8(static_cast<uint8_t>(v & 0xFF)); }
    void u32(uint32_t v) { u8(static_cast<uint8_t>(v >> 24));
                          u8(static_cast<uint8_t>(v >> 16));
                          u8(static_cast<uint8_t>(v >> 8));
                          u8(static_cast<uint8_t>(v & 0xFF)); }
    void bytes(const uint8_t* p, uint32_t n)
    {
        for (uint32_t i = 0; i < n; ++i)
            u8(p[i]);
    }
    void patchU32(size_t off, uint32_t v)
    {
        b[off]     = static_cast<uint8_t>((v >> 24) & 0xFF);
        b[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFF);
        b[off + 2] = static_cast<uint8_t>((v >> 8) & 0xFF);
        b[off + 3] = static_cast<uint8_t>(v & 0xFF);
    }
};

static std::vector<uint8_t> buildHintBlob(const std::vector<HintPacket>& pkts)
{
    BlobWriter w;
    w.u16(static_cast<uint16_t>(pkts.size())); // packetCount
    w.u16(0);                                  // reserved

    struct SelfPatch { size_t offsetFieldPos; std::vector<uint8_t> data; };
    std::vector<SelfPatch> patches;

    for (size_t pi = 0; pi < pkts.size(); ++pi) {
        const HintPacket& pk = pkts[pi];

        w.u32(static_cast<uint32_t>(pk.xmit)); // relativeXmitTime (signed)
        w.u8(0);                               // reserved1/P/X/reserved2
        w.u8(static_cast<uint8_t>((pk.marker ? 0x80 : 0) |
                                  (pk.payloadType & 0x7F)));
        w.u16(static_cast<uint16_t>(pi));      // source sequenceNumber
        w.u16(0);                              // reserved3/extra/b/repeat
        w.u16(static_cast<uint16_t>(pk.instrs.size()));

        for (size_t ii = 0; ii < pk.instrs.size(); ++ii) {
            const HintInstr& in = pk.instrs[ii];
            if (!in.raw.empty()) {
                w.bytes(&in.raw[0], static_cast<uint32_t>(in.raw.size()));
                continue;
            }
            w.u8(static_cast<uint8_t>(in.type));
            if (in.type == 0) {
                for (int i = 0; i < 15; ++i)
                    w.u8(0);
            } else if (in.type == 1) {
                w.u8(static_cast<uint8_t>(in.imm.size()));
                for (uint32_t i = 0; i < 14; ++i)
                    w.u8(i < in.imm.size() ? in.imm[i] : 0);
            } else if (in.type == 2) {
                w.u8(in.refIdx);
                w.u16(in.length);
                w.u32(in.sampleNumber);
                size_t offPos = w.b.size();
                w.u32(in.sampleOffset);
                w.u16(in.bytesPerBlock);
                w.u16(in.samplesPerBlock);
                if (in.refIdx == 0xFF && !in.embedded.empty()) {
                    SelfPatch sp;
                    sp.offsetFieldPos = offPos;
                    sp.data = in.embedded;
                    patches.push_back(sp);
                }
            }
        }
    }

    for (size_t i = 0; i < patches.size(); ++i) {
        uint32_t off = static_cast<uint32_t>(w.b.size());
        w.patchU32(patches[i].offsetFieldPos, off);
        w.bytes(&patches[i].data[0],
                static_cast<uint32_t>(patches[i].data.size()));
    }

    return w.b;
}

// ---------------------------------------------------------------------------
// Raw hint parser used for white-box assertions on output blobs
// ---------------------------------------------------------------------------

struct RawEntry {
    int      type;
    uint8_t  refIdx;
    uint16_t length;
    uint32_t sampleNumber;
    uint32_t sampleOffset;
    uint16_t bytesPerBlock;
    uint16_t samplesPerBlock;
};

struct RawPacket {
    int32_t  xmit;
    bool     marker;
    uint8_t  payloadType;
    uint16_t seq;
    uint16_t entryCount;
    std::vector<RawEntry> entries;
};

struct RawHint {
    uint16_t packetCount;
    std::vector<RawPacket> packets;
};

static uint16_t rp_rd16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

static uint32_t rp_rd32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

static bool parseRawHint(const std::vector<uint8_t>& s, RawHint& out)
{
    if (s.size() < 4)
        return false;
    const uint8_t* p = &s[0];
    uint32_t n = static_cast<uint32_t>(s.size());
    uint32_t pos = 0;

    out.packetCount = rp_rd16(p + pos);
    pos += 4;

    for (uint16_t pi = 0; pi < out.packetCount; ++pi) {
        if (pos + 12 > n)
            return false;
        RawPacket pk;
        pk.xmit = static_cast<int32_t>(rp_rd32(p + pos));
        pk.marker = (p[pos + 5] & 0x80) != 0;
        pk.payloadType = static_cast<uint8_t>(p[pos + 5] & 0x7F);
        pk.seq = rp_rd16(p + pos + 6);
        uint16_t flags = rp_rd16(p + pos + 8);
        bool extra = (flags & 0x0004) != 0;
        pk.entryCount = rp_rd16(p + pos + 10);
        pos += 12;

        if (extra) {
            if (pos + 4 > n)
                return false;
            uint32_t extraLen = rp_rd32(p + pos);
            if (extraLen < 4 || static_cast<uint64_t>(pos) + extraLen > n)
                return false;
            uint32_t ep = pos + 4;
            uint32_t end = pos + extraLen;
            while (ep + 8 <= end) {
                uint32_t entryLen = rp_rd32(p + ep);
                if (entryLen < 8 ||
                    static_cast<uint64_t>(ep) + entryLen > end)
                    return false;
                ep += entryLen;
            }
            if (ep != end)
                return false;
            pos = end;
        }

        for (uint16_t ei = 0; ei < pk.entryCount; ++ei) {
            if (pos + 1 > n)
                return false;
            uint32_t es = pos;
            uint8_t type = p[pos];
            RawEntry e;
            e.type = type;
            e.refIdx = 0;
            e.length = 0;
            e.sampleNumber = 0;
            e.sampleOffset = 0;
            e.bytesPerBlock = 1;
            e.samplesPerBlock = 1;

            if (type == 0) {
                if (es + 16 > n)
                    return false;
                pos = es + 16;
            } else if (type == 1) {
                if (es + 16 > n)
                    return false;
                pos = es + 16;
            } else if (type == 2) {
                if (es + 16 > n)
                    return false;
                e.refIdx = p[es + 1];
                e.length = rp_rd16(p + es + 2);
                e.sampleNumber = rp_rd32(p + es + 4);
                e.sampleOffset = rp_rd32(p + es + 8);
                e.bytesPerBlock = rp_rd16(p + es + 12);
                e.samplesPerBlock = rp_rd16(p + es + 14);
                pos = es + 16;
            } else if (type == 3) {
                if (es + 16 > n)
                    return false;
                pos = es + 16;
            } else {
                return false;
            }
            pk.entries.push_back(e);
        }
        out.packets.push_back(pk);
    }
    return pos <= n;
}

// ---------------------------------------------------------------------------
// High level RTP packet reading helpers
// ---------------------------------------------------------------------------

struct PacketInfo {
    bool        read;
    uint16_t    packetCount;
    uint8_t     marker;
    uint8_t     payloadType;
    uint16_t    seq;
    uint32_t    timestamp;
    int32_t     transmitOffset;
    std::vector<uint8_t> payload;
};

static bool readRtpPacket(MP4FileHandle f, MP4TrackId h, uint32_t sample,
                          uint16_t index, PacketInfo& info,
                          bool includePayload = true)
{
    uint16_t count = 0;
    if (!MP4ReadRtpHint(f, h, static_cast<MP4SampleId>(sample), &count))
        return false;
    info.packetCount = count;
    if (index >= count)
        return false;

    uint8_t* bytes = NULL;
    uint32_t nbytes = 0;
    if (!MP4ReadRtpPacket(f, h, index, &bytes, &nbytes, 0, true,
                          includePayload))
        return false;
    if (bytes == NULL || nbytes < 12) {
        MP4Free(bytes);
        return false;
    }

    info.marker = static_cast<uint8_t>((bytes[1] >> 7) & 1);
    info.payloadType = static_cast<uint8_t>(bytes[1] & 0x7F);
    info.seq = static_cast<uint16_t>((bytes[2] << 8) | bytes[3]);
    info.timestamp = rp_rd32(bytes + 4);
    info.transmitOffset = MP4GetRtpPacketTransmitOffset(f, h, index);
    if (includePayload && nbytes > 12)
        info.payload.assign(bytes + 12, bytes + nbytes);

    MP4Free(bytes);
    info.read = true;
    return true;
}

static bool readSampleBytes(MP4FileHandle f, MP4TrackId t, uint32_t id,
                            std::vector<uint8_t>& out)
{
    uint8_t* p = NULL;
    uint32_t n = 0;
    if (!MP4ReadSample(f, t, static_cast<MP4SampleId>(id), &p, &n))
        return false;
    if (p == NULL) {
        MP4Free(p);
        return false;
    }
    out.assign(p, p + n);
    MP4Free(p);
    return true;
}

static bool integerProp(MP4FileHandle f, MP4TrackId t, const char* name,
                        uint64_t& value)
{
    return MP4GetTrackIntegerProperty(f, t, name, &value) != false;
}

// ---------------------------------------------------------------------------
// Source file construction
// ---------------------------------------------------------------------------

struct EditSpec {
    bool     empty;
    uint64_t mediaTime;
    uint64_t duration;
};

struct SourceSpec {
    std::string path;
    uint32_t movieTs = 1000;
    uint32_t trackTs = 1000;
    bool     avc1 = false;
    uint32_t n = 0;
    std::vector<uint32_t> dur;
    std::vector<std::vector<uint8_t> > media;
    std::vector<EditSpec> edits;
    // Optional fully-built hint blobs, one per hint sample (size n).
    std::vector<std::vector<uint8_t> > hintBlobs;
    // Optional high-level hint builder output instead of hintBlobs.
    std::vector<std::vector<HintPacket> > hintPackets;
    const char* payloadName = "MP4V-ES";
    uint8_t payloadNumber = 96;
    std::vector<uint8_t> sps;
    std::vector<uint8_t> pps;
    uint8_t avcProfile = 66;
    uint8_t avcCompat = 0;
    uint8_t avcLevel = 30;
};

static bool buildSourceFile(const SourceSpec& s)
{
    std::remove(s.path.c_str());
    MP4FileHandle f = MP4Create(s.path.c_str());
    if (f == MP4_INVALID_FILE_HANDLE)
        return false;

    if (!MP4SetTimeScale(f, s.movieTs)) {
        MP4Close(f);
        return false;
    }

    MP4TrackId media = MP4_INVALID_TRACK_ID;
    if (s.avc1) {
        media = MP4AddH264VideoTrack(f, s.trackTs,
                                      s.dur.empty() ? 100 : s.dur[0],
                                      16, 16,
                                      s.avcProfile, s.avcCompat, s.avcLevel, 3);
        if (media == MP4_INVALID_TRACK_ID) { MP4Close(f); return false; }
        if (!s.sps.empty())
            MP4AddH264SequenceParameterSet(f, media, &s.sps[0],
                                           static_cast<uint32_t>(s.sps.size()));
        if (!s.pps.empty())
            MP4AddH264PictureParameterSet(f, media, &s.pps[0],
                                         static_cast<uint32_t>(s.pps.size()));
    } else {
        media = MP4AddVideoTrack(f, s.trackTs,
                                 s.dur.empty() ? 100 : s.dur[0],
                                 16, 16, MP4_MPEG4_VIDEO_TYPE);
        if (media == MP4_INVALID_TRACK_ID) { MP4Close(f); return false; }
        static const uint8_t kConfig[] = {0x12, 0x34, 0x56};
        if (!MP4SetTrackESConfiguration(f, media, kConfig, sizeof(kConfig))) {
            MP4Close(f);
            return false;
        }
    }

    for (uint32_t i = 0; i < s.n; ++i) {
        const std::vector<uint8_t>& payload = s.media[i];
        uint32_t dur = s.dur.empty() ? 100 : s.dur[i];
        if (!MP4WriteSample(f, media,
                            payload.empty() ? NULL : &payload[0],
                            static_cast<uint32_t>(payload.size()),
                            dur, 0, true)) {
            MP4Close(f);
            return false;
        }
    }

    MP4TrackId hint = MP4AddHintTrack(f, media);
    if (hint == MP4_INVALID_TRACK_ID) { MP4Close(f); return false; }
    uint8_t payloadNumber = s.payloadNumber;
    if (!MP4SetHintTrackRtpPayload(f, hint, s.payloadName, &payloadNumber,
                                   1400)) {
        MP4Close(f);
        return false;
    }

    if (!s.hintBlobs.empty()) {
        for (uint32_t i = 0; i < s.n; ++i) {
            const std::vector<uint8_t>& blob = s.hintBlobs[i];
            uint32_t dur = s.dur.empty() ? 100 : s.dur[i];
            if (!MP4WriteSample(f, hint, &blob[0],
                                static_cast<uint32_t>(blob.size()),
                                dur, 0, true)) {
                MP4Close(f);
                return false;
            }
        }
    } else if (!s.hintPackets.empty()) {
        for (uint32_t i = 0; i < s.n; ++i) {
            std::vector<uint8_t> blob = buildHintBlob(s.hintPackets[i]);
            uint32_t dur = s.dur.empty() ? 100 : s.dur[i];
            if (!MP4WriteSample(f, hint, &blob[0],
                                static_cast<uint32_t>(blob.size()),
                                dur, 0, true)) {
                MP4Close(f);
                return false;
            }
        }
    } else {
        // Default: one packet per hint sample referencing its own media sample.
        for (uint32_t i = 0; i < s.n; ++i) {
            HintPacket pk;
            HintInstr ref = makeMediaRef(i + 1, 0,
                static_cast<uint16_t>(s.media[i].size() > 65535
                                          ? 65535 : s.media[i].size()));
            pk.instrs.push_back(ref);
            std::vector<HintPacket> one;
            one.push_back(pk);
            std::vector<uint8_t> blob = buildHintBlob(one);
            uint32_t dur = s.dur.empty() ? 100 : s.dur[i];
            if (!MP4WriteSample(f, hint, &blob[0],
                                static_cast<uint32_t>(blob.size()),
                                dur, 0, true)) {
                MP4Close(f);
                return false;
            }
        }
    }

    for (size_t i = 0; i < s.edits.size(); ++i) {
        const EditSpec& e = s.edits[i];
        MP4Timestamp start = e.empty ? MP4_INVALID_TIMESTAMP
                                      : static_cast<MP4Timestamp>(e.mediaTime);
        if (MP4AddTrackEdit(f, media, MP4_INVALID_EDIT_ID, start,
                            static_cast<MP4Duration>(e.duration),
                            false) == MP4_INVALID_EDIT_ID) {
            MP4Close(f);
            return false;
        }
    }

    MP4Close(f);
    return true;
}

// The exact shape used by task_support/baseline.cpp (library high-level
// RTP hint construction, including the ES-config self reference and the
// i==3 ? 4 : i media reference trick), isolated into our own directory.
static bool buildBaselineShape(const std::string& path)
{
    std::remove(path.c_str());
    MP4FileHandle f = MP4Create(path.c_str());
    if (f == MP4_INVALID_FILE_HANDLE)
        return false;
    MP4SetTimeScale(f, 1000);
    MP4TrackId m = MP4AddVideoTrack(f, 1000, 100, 16, 16,
                                    MP4_MPEG4_VIDEO_TYPE);
    if (m == MP4_INVALID_TRACK_ID) { MP4Close(f); return false; }
    const uint8_t config[] = {0x12, 0x34, 0x56};
    if (!MP4SetTrackESConfiguration(f, m, config, sizeof(config))) {
        MP4Close(f); return false;
    }
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t bytes[] = {static_cast<uint8_t>('A' + i),
                           static_cast<uint8_t>(i)};
        if (!MP4WriteSample(f, m, bytes, sizeof(bytes), 100, 0, true)) {
            MP4Close(f); return false;
        }
    }
    MP4TrackId h = MP4AddHintTrack(f, m);
    if (h == MP4_INVALID_TRACK_ID) { MP4Close(f); return false; }
    uint8_t payload = 96;
    if (!MP4SetHintTrackRtpPayload(f, h, "MP4V-ES", &payload, 1400)) {
        MP4Close(f); return false;
    }
    for (unsigned i = 1; i <= 4; ++i) {
        if (!MP4AddRtpHint(f, h)) { MP4Close(f); return false; }
        if (!MP4AddRtpESConfigurationPacket(f, h)) {
            MP4Close(f); return false;
        }
        if (!MP4AddRtpPacket(f, h, true, -3)) {
            MP4Close(f); return false;
        }
        const uint8_t immediate[] = {'!'};
        if (!MP4AddRtpImmediateData(f, h, immediate, 1)) {
            MP4Close(f); return false;
        }
        if (!MP4AddRtpSampleData(f, h, i == 3 ? 4 : i, 0, 1)) {
            MP4Close(f); return false;
        }
        if (!MP4WriteRtpHint(f, h, 100, true)) {
            MP4Close(f); return false;
        }
    }
    if (MP4AddTrackEdit(f, m, MP4_INVALID_EDIT_ID, UINT64_MAX, 50)
        == MP4_INVALID_EDIT_ID) { MP4Close(f); return false; }
    if (MP4AddTrackEdit(f, m, MP4_INVALID_EDIT_ID, 200, 200)
        == MP4_INVALID_EDIT_ID) { MP4Close(f); return false; }
    if (MP4AddTrackEdit(f, m, MP4_INVALID_EDIT_ID, UINT64_MAX, 50)
        == MP4_INVALID_EDIT_ID) { MP4Close(f); return false; }
    if (MP4AddTrackEdit(f, m, MP4_INVALID_EDIT_ID, 0, 200)
        == MP4_INVALID_EDIT_ID) { MP4Close(f); return false; }
    if (MP4AddTrackEdit(f, m, MP4_INVALID_EDIT_ID, 200, 200)
        == MP4_INVALID_EDIT_ID) { MP4Close(f); return false; }
    MP4Close(f);
    return true;
}

static MP4TrackId firstHintTrack(MP4FileHandle f)
{
    return MP4FindTrackId(f, 0, MP4_HINT_TRACK_TYPE);
}

static MP4TrackId firstVideoTrack(MP4FileHandle f)
{
    return MP4FindTrackId(f, 0, MP4_VIDEO_TRACK_TYPE);
}

// ---------------------------------------------------------------------------
// Group: occurrence
// ---------------------------------------------------------------------------

// The rich fixture plan used by the example-driven pipeline case.
// N=5 samples, all duration 100 at track/movie timescale 1000.
static SourceSpec makeRichSpec(const std::string& path)
{
    SourceSpec s;
    s.path = path;
    s.movieTs = 1000;
    s.trackTs = 1000;
    s.n = 5;
    s.dur.assign(5, 100);
    for (uint32_t k = 1; k <= 5; ++k) {
        std::vector<uint8_t> payload;
        payload.push_back(static_cast<uint8_t>(0x40 + k)); // 'A'..'E'
        payload.push_back(static_cast<uint8_t>(k));
        s.media.push_back(payload);
    }
    s.edits.push_back(EditSpec{true, 0, 50});    // leading gap
    s.edits.push_back(EditSpec{false, 300, 200}); // [4,5]
    s.edits.push_back(EditSpec{true, 0, 30});    // middle gap
    s.edits.push_back(EditSpec{false, 0, 300});  // [1,2,3]
    s.edits.push_back(EditSpec{false, 100, 300});// [2,3,4] repeated/reordered
    s.edits.push_back(EditSpec{true, 0, 20});    // middle gap
    s.edits.push_back(EditSpec{false, 0, 200});  // [1,2] repeated

    s.hintPackets.resize(5);

    // hint 1: self embedded config-like bytes; packet with null+immediate+
    // media self reference.
    {
        std::vector<HintPacket>& hp = s.hintPackets[0];
        HintPacket p0;
        const uint8_t e1[] = {0xA1, 0xB1, 0xC1};
        p0.instrs.push_back(makeSelfEmbed(1, e1, sizeof(e1)));
        hp.push_back(p0);

        HintPacket p1;
        p1.xmit = -1;
        p1.marker = true;
        p1.payloadType = 97;
        const uint8_t bang[] = {'!'};
        p1.instrs.push_back(makeNullInstr());
        p1.instrs.push_back(makeImmediate(bang, 1));
        p1.instrs.push_back(makeMediaRef(1, 0, 2));
        hp.push_back(p1);
    }

    // hint 2: only sample 2 is common to every occurrence segment, so its
    // media reference points at itself; content is checked end-to-end and
    // the rewritten id is checked white-box per occurrence.
    {
        std::vector<HintPacket>& hp = s.hintPackets[1];
        HintPacket p0;
        const uint8_t e2[] = {0xA2, 0xB2};
        p0.instrs.push_back(makeSelfEmbed(2, e2, sizeof(e2)));
        hp.push_back(p0);

        HintPacket p1;
        p1.xmit = -2;
        p1.marker = true;
        const uint8_t q[] = {0x3F, 0x02}; // '?' followed by sample index
        p1.instrs.push_back(makeNullInstr());
        p1.instrs.push_back(makeImmediate(q, sizeof(q)));
        p1.instrs.push_back(makeMediaRef(2, 0, 2));
        hp.push_back(p1);
    }

    // hint 3: cross-media reference to sample 2 plus a second reference into
    // sample 3; this hint is emitted in occurrences [1,2,3] and [2,3,4].
    {
        std::vector<HintPacket>& hp = s.hintPackets[2];
        HintPacket p0;
        const uint8_t e3[] = {0xA3, 0xB3, 0xC3, 0xD3};
        p0.instrs.push_back(makeSelfEmbed(3, e3, sizeof(e3)));
        hp.push_back(p0);

        HintPacket p1;
        p1.xmit = -3;
        p1.marker = true;
        p1.payloadType = 98;
        const uint8_t hash[] = {'#'};
        p1.instrs.push_back(makeNullInstr());
        p1.instrs.push_back(makeImmediate(hash, 1));
        p1.instrs.push_back(makeMediaRef(2, 0, 2));
        p1.instrs.push_back(makeMediaRef(3, 1, 1));
        hp.push_back(p1);
    }

    // hint 4: consumed by [4,5] and [2,3,4]; common sample is 4.
    {
        std::vector<HintPacket>& hp = s.hintPackets[3];
        HintPacket p0;
        const uint8_t e4[] = {0xA4};
        p0.instrs.push_back(makeSelfEmbed(4, e4, sizeof(e4)));
        hp.push_back(p0);

        HintPacket p1;
        p1.xmit = -4;
        p1.marker = true;
        const uint8_t dollar[] = {'$'};
        p1.instrs.push_back(makeImmediate(dollar, 1));
        p1.instrs.push_back(makeMediaRef(4, 0, 2));
        hp.push_back(p1);
    }

    // hint 5: sample-first instruction order and a null-only third packet.
    {
        std::vector<HintPacket>& hp = s.hintPackets[4];
        HintPacket p0;
        const uint8_t e5[] = {0xA5, 0x55};
        p0.instrs.push_back(makeSelfEmbed(5, e5, sizeof(e5)));
        hp.push_back(p0);

        HintPacket p1;
        p1.xmit = -5;
        p1.marker = true;
        p1.payloadType = 99;
        const uint8_t amp[] = {'&'};
        p1.instrs.push_back(makeMediaRef(5, 0, 2));
        p1.instrs.push_back(makeImmediate(amp, 1));
        hp.push_back(p1);

        HintPacket p2;
        p2.instrs.push_back(makeNullInstr());
        hp.push_back(p2);
    }

    return s;
}

// Expected output slot table for the rich plan (mirrors the edit walk).
struct ExpectedSlot {
    uint32_t outHintId;
    bool     blank;
    uint32_t srcHint;   // 0 for blank
    uint64_t dts;
    uint64_t dur;
};

static void richExpectedSlots(std::vector<ExpectedSlot>& slots,
                              std::vector<uint32_t>& mediaCopyOrder,
                              std::vector<uint64_t>& outEditMediaTime,
                              std::vector<uint64_t>& outEditDuration,
                              uint64_t& tkDuration)
{
    slots.clear();
    mediaCopyOrder.clear();
    outEditMediaTime.clear();
    outEditDuration.clear();
    tkDuration = 0;

    uint64_t hintClock = 0;
    uint64_t mediaCopiedDuration = 0;
    uint32_t outHintId = 0;

    // Same edit sequence as makeRichSpec.
    struct E { bool empty; uint64_t mt; uint64_t d; uint32_t a, b; };
    std::vector<E> es;
    es.push_back(E{true, 0, 50, 0, 0});
    es.push_back(E{false, 300, 200, 4, 5});
    es.push_back(E{true, 0, 30, 0, 0});
    es.push_back(E{false, 0, 300, 1, 3});
    es.push_back(E{false, 100, 300, 2, 4});
    es.push_back(E{true, 0, 20, 0, 0});
    es.push_back(E{false, 0, 200, 1, 2});

    for (size_t i = 0; i < es.size(); ++i) {
        const E& e = es[i];
        outEditDuration.push_back(e.d); // scales all 1000 -> identity
        tkDuration += e.d;
        if (e.empty) {
            ++outHintId;
            ExpectedSlot sl;
            sl.outHintId = outHintId;
            sl.blank = true;
            sl.srcHint = 0;
            sl.dts = hintClock;
            sl.dur = e.d;
            slots.push_back(sl);
            hintClock += e.d;
            outEditMediaTime.push_back(MP4_INVALID_TIMESTAMP);
        } else {
            outEditMediaTime.push_back(mediaCopiedDuration);
            for (uint32_t s = e.a; s <= e.b; ++s) {
                mediaCopyOrder.push_back(s);
                ++outHintId;
                ExpectedSlot sl;
                sl.outHintId = outHintId;
                sl.blank = false;
                sl.srcHint = s;
                sl.dts = hintClock;
                sl.dur = 100;
                slots.push_back(sl);
                hintClock += 100;
                mediaCopiedDuration += 100;
            }
        }
    }
}

static int case_rich_example_pipeline(void)
{
    const std::string srcPath = testPath("rich-source.mp4");
    const std::string outPath = testPath("rich-example-out.mp4");

    SourceSpec spec = makeRichSpec(srcPath);
    TASK_CHECK(buildSourceFile(spec));
    std::remove(outPath.c_str());

    // The task requires the test to hand its generated input to the example
    // and then verify the reopened result through the real read entry.
    TASK_CHECK(runExample(srcPath, outPath));

    MP4FileHandle out = MP4Read(outPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);

    MP4TrackId media = firstVideoTrack(out);
    MP4TrackId hint = firstHintTrack(out);
    TASK_CHECK(media != MP4_INVALID_TRACK_ID);
    TASK_CHECK(hint != MP4_INVALID_TRACK_ID);
    TASK_CHECK(MP4GetNumberOfTracks(out) == 2);
    TASK_CHECK(MP4GetHintTrackReferenceTrackId(out, hint) == media);
    TASK_CHECK(MP4GetTrackNumberOfEdits(out, hint) == 0);

    std::vector<ExpectedSlot> slots;
    std::vector<uint32_t> copyOrder;
    std::vector<uint64_t> editMediaTime;
    std::vector<uint64_t> editDuration;
    uint64_t tk = 0;
    richExpectedSlots(slots, copyOrder, editMediaTime, editDuration, tk);

    TASK_CHECK(MP4GetTrackNumberOfSamples(out, media) == copyOrder.size());
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, hint) == slots.size());
    TASK_CHECK(copyOrder.size() == 10);
    TASK_CHECK(slots.size() == 13);

    // Open the source for expected media payloads.
    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcMedia = firstVideoTrack(src);
    TASK_CHECK(srcMedia != MP4_INVALID_TRACK_ID);

    // Media sample timing, sync and payload follow the occurrence order.
    for (uint32_t q = 1; q <= copyOrder.size(); ++q) {
        uint32_t srcId = copyOrder[q - 1];
        TASK_CHECK(MP4GetSampleTime(out, media, q) ==
                   static_cast<MP4Timestamp>((q - 1) * 100));
        TASK_CHECK(MP4GetSampleDuration(out, media, q) == 100);
        TASK_CHECK(MP4GetSampleSync(out, media, q) != 0);

        std::vector<uint8_t> got, want;
        TASK_CHECK(readSampleBytes(out, media, q, got));
        TASK_CHECK(readSampleBytes(src, srcMedia, srcId, want));
        TASK_CHECK(got == want);
    }

    // Output edit list mirrors the source with rebound media times.
    TASK_CHECK(MP4GetTrackNumberOfEdits(out, media) == editDuration.size());
    for (uint32_t e = 1; e <= editDuration.size(); ++e) {
        uint64_t gotDur = MP4GetTrackEditDuration(out, media, e);
        uint64_t gotStart = MP4GetTrackEditMediaStart(out, media, e);
        TASK_CHECK(gotDur == editDuration[e - 1]);
        if (editMediaTime[e - 1] == MP4_INVALID_TIMESTAMP) {
            TASK_CHECK(gotStart == MP4_INVALID_TIMESTAMP ||
                       gotStart == 0xFFFFFFFFULL);
        } else {
            TASK_CHECK(gotStart == editMediaTime[e - 1]);
        }
    }

    // mdhd vs tkhd durations: media excludes gaps, hint includes them;
    // both tkhd movie durations are equal.
    uint64_t tkMedia = 0, tkHint = 0;
    TASK_CHECK(integerProp(out, media, "tkhd.duration", tkMedia));
    TASK_CHECK(integerProp(out, hint, "tkhd.duration", tkHint));
    TASK_CHECK(tkMedia == tk);
    TASK_CHECK(tkHint == tk);
    TASK_CHECK(MP4GetTrackDuration(out, media) == 1000); // 10 samples * 100
    TASK_CHECK(MP4GetTrackDuration(out, hint) == 1100); // includes gaps

    // Hint sample DTS/durations follow the full timeline with blanks.
    for (size_t i = 0; i < slots.size(); ++i) {
        const ExpectedSlot& sl = slots[i];
        TASK_CHECK(MP4GetSampleTime(out, hint, sl.outHintId) == sl.dts);
        TASK_CHECK(MP4GetSampleDuration(out, hint, sl.outHintId) == sl.dur);
    }

    // Deterministic-ish RTP timestamp base (sequence start stays random).
    MP4Timestamp rtpBase = MP4GetRtpTimestampStart(out, hint);

    // Blank slots read as zero-packet samples and carry the gap duration.
    const uint32_t blankIds[3] = {1, 4, 11};
    const uint64_t blankDts[3] = {0, 250, 880};
    const uint64_t blankDur[3] = {50, 30, 20};
    for (int i = 0; i < 3; ++i) {
        uint16_t cnt = 999;
        TASK_CHECK(MP4ReadRtpHint(out, hint, blankIds[i], &cnt));
        TASK_CHECK(cnt == 0);
        std::vector<uint8_t> blob;
        TASK_CHECK(readSampleBytes(out, hint, blankIds[i], blob));
        TASK_CHECK(blob.size() == 4 && blob[0] == 0 && blob[1] == 0);
        TASK_CHECK(MP4GetSampleTime(out, hint, blankIds[i]) == blankDts[i]);
        TASK_CHECK(MP4GetSampleDuration(out, hint, blankIds[i]) ==
                   blankDur[i]);
    }

    // End-to-end packet content, markers, payload types and transmit
    // offsets for the key transformed slots.
    struct PktExpect {
        uint32_t hintSample;
        uint16_t pkt;
        uint8_t marker;
        uint8_t pt;
        int32_t xmit;
        const uint8_t* payload;
        uint32_t payloadLen;
        uint64_t dts;
    };
    const uint8_t e1[] = {0xA1, 0xB1, 0xC1};
    const uint8_t p_h1_p1[] = {'!', 0x41, 0x01};
    const uint8_t e2[] = {0xA2, 0xB2};
    const uint8_t p_h6_p1[] = {0x3F, 0x02, 0x42, 0x02};
    const uint8_t e3[] = {0xA3, 0xB3, 0xC3, 0xD3};
    const uint8_t p_h7_p1[] = {0x23, 0x42, 0x02, 0x03};
    const uint8_t e4[] = {0xA4};
    const uint8_t p_h2_p1[] = {'$', 0x44, 0x04};
    const uint8_t e5[] = {0xA5, 0x55};
    const uint8_t p_h3_p1[] = {0x45, 0x05, '&'};
    const PktExpect expects[] = {
        {2, 0, 0, 96, 0,    e4, sizeof(e4), 50},
        {2, 1, 1, 96, -4,   p_h2_p1, sizeof(p_h2_p1), 50},
        {3, 0, 0, 96, 0,    e5, sizeof(e5), 150},
        {3, 1, 1, 99, -5,   p_h3_p1, sizeof(p_h3_p1), 150},
        {5, 0, 0, 96, 0,    e1, sizeof(e1), 280},
        {5, 1, 1, 97, -1,   p_h1_p1, sizeof(p_h1_p1), 280},
        {6, 0, 0, 96, 0,    e2, sizeof(e2), 380},
        {6, 1, 1, 96, -2,   p_h6_p1, sizeof(p_h6_p1), 380},
        {7, 0, 0, 96, 0,    e3, sizeof(e3), 480},
        {7, 1, 1, 98, -3,   p_h7_p1, sizeof(p_h7_p1), 480},
        {8, 1, 1, 96, -2,   p_h6_p1, sizeof(p_h6_p1), 580},
        {9, 1, 1, 98, -3,   p_h7_p1, sizeof(p_h7_p1), 680},
        {10, 1, 1, 96, -4,  p_h2_p1, sizeof(p_h2_p1), 780},
        {12, 1, 1, 97, -1,  p_h1_p1, sizeof(p_h1_p1), 900},
        {13, 1, 1, 96, -2,  p_h6_p1, sizeof(p_h6_p1), 1000},
    };
    for (size_t i = 0; i < sizeof(expects) / sizeof(expects[0]); ++i) {
        const PktExpect& e = expects[i];
        PacketInfo pi;
        TASK_CHECK(readRtpPacket(out, hint, e.hintSample, e.pkt, pi));
        TASK_CHECK(pi.marker == e.marker);
        TASK_CHECK(pi.payloadType == e.pt);
        TASK_CHECK(pi.transmitOffset == e.xmit);
        TASK_CHECK(pi.payload.size() == e.payloadLen);
        TASK_CHECK(std::memcmp(pi.payload.data(), e.payload, e.payloadLen) == 0);
        uint32_t expectedTs = static_cast<uint32_t>(
            (rtpBase + e.dts) & 0xFFFFFFFFULL);
        TASK_CHECK(pi.timestamp == expectedTs);
    }

    // h3 has a third, null-only packet with an empty payload.
    {
        PacketInfo pi;
        TASK_CHECK(readRtpPacket(out, hint, 3, 2, pi));
        TASK_CHECK(pi.packetCount == 3);
        TASK_CHECK(pi.payload.empty());
        TASK_CHECK(pi.marker == 0 && pi.payloadType == 96);
    }

    // White-box: rewritten instruction ids and globally consecutive raw
    // sequence fields (0..20, u16).
    uint64_t globalSeq = 0;
    for (uint32_t h = 1; h <= slots.size(); ++h) {
        std::vector<uint8_t> blob;
        TASK_CHECK(readSampleBytes(out, hint, h, blob));
        RawHint rh;
        TASK_CHECK(parseRawHint(blob, rh));
        for (size_t pi = 0; pi < rh.packets.size(); ++pi) {
            TASK_CHECK(rh.packets[pi].seq ==
                       static_cast<uint16_t>(globalSeq & 0xFFFF));
            ++globalSeq;
        }
    }
    TASK_CHECK(globalSeq == 21);

    // Specific remapping identities:
    //  h6 = source hint2 in occurrence [1,2,3] base 3 -> media ref 2 -> 4
    //  h8 = source hint2 in occurrence [2,3,4] base 6 -> media ref 2 -> 6
    //  h7 = source hint3 in [1,2,3] base3: refs 2->4, 3->5; self -> 7
    //  h9 = source hint3 in [2,3,4] base6: refs 2->6, 3->7; self -> 9
    //  h2 = source hint4 in [4,5] base1: media ref 4 -> 1; self -> 2
    //  h10 = source hint4 in [2,3,4] base6: media ref 4 -> 8; self -> 10
    //  h5 = source hint1 in [1,2,3] base3: media ref 1 -> 3; self -> 5
    //  h12 = source hint1 in [1,2] base9: media ref 1 -> 9; self -> 12
    //  h13 = source hint2 in [1,2] base9: media ref 2 -> 10; self -> 13
    struct IdCheck { uint32_t hintSample; uint16_t packet; size_t entry;
                     uint8_t ref; uint32_t sampleNumber; };
    const IdCheck idChecks[] = {
        {6, 0, 0, 0xFF, 6},            // h6 self -> new hint id 6
        {6, 1, 2, 0x00, 4},            // h6 media ref src2 -> new media 4
        {8, 0, 0, 0xFF, 8},            // h8 self -> 8
        {8, 1, 2, 0x00, 6},            // h8 media ref src2 -> new media 6
        {7, 0, 0, 0xFF, 7},            // h7 self -> 7
        {7, 1, 2, 0x00, 4},            // h7 cross ref src2 -> 4
        {7, 1, 3, 0x00, 5},            // h7 ref src3 -> 5
        {9, 0, 0, 0xFF, 9},            // h9 self -> 9
        {9, 1, 2, 0x00, 6},            // h9 cross ref src2 -> 6
        {9, 1, 3, 0x00, 7},            // h9 ref src3 -> 7
        {2, 0, 0, 0xFF, 2},            // h2 self -> 2
        {2, 1, 1, 0x00, 1},            // h2 media ref src4 -> new media 1
        {10, 0, 0, 0xFF, 10},          // h10 self -> 10
        {10, 1, 1, 0x00, 8},           // h10 media ref src4 -> new media 8
        {5, 0, 0, 0xFF, 5},            // h5 self -> 5
        {5, 1, 2, 0x00, 3},            // h5 media ref src1 -> 3
        {12, 0, 0, 0xFF, 12},          // h12 self -> 12
        {12, 1, 2, 0x00, 9},           // h12 media ref src1 -> 9
        {13, 0, 0, 0xFF, 13},          // h13 self -> 13
        {13, 1, 2, 0x00, 10},          // h13 media ref src2 -> 10
    };
    for (size_t i = 0; i < sizeof(idChecks) / sizeof(idChecks[0]); ++i) {
        const IdCheck& c = idChecks[i];
        std::vector<uint8_t> blob;
        TASK_CHECK(readSampleBytes(out, hint, c.hintSample, blob));
        RawHint rh;
        TASK_CHECK(parseRawHint(blob, rh));
        TASK_CHECK(c.packet < rh.packets.size());
        const RawPacket& pk = rh.packets[c.packet];
        TASK_CHECK(c.entry < pk.entries.size());
        const RawEntry& e = pk.entries[c.entry];
        TASK_CHECK(e.refIdx == c.ref);
        TASK_CHECK(e.sampleNumber == c.sampleNumber);
    }

    // Adjacent packet sequence numbers differ by exactly 1 mod 65536 when
    // read through the real entry (random library start allowed).
    int havePrev = 0;
    uint16_t prevSeq = 0;
    uint64_t packetTotal = 0;
    for (uint32_t h = 1; h <= slots.size(); ++h) {
        uint16_t cnt = 0;
        TASK_CHECK(MP4ReadRtpHint(out, hint, h, &cnt));
        for (uint16_t i = 0; i < cnt; ++i) {
            PacketInfo pi;
            TASK_CHECK(readRtpPacket(out, hint, h, i, pi, false));
            if (havePrev)
                TASK_CHECK(static_cast<uint16_t>(pi.seq - prevSeq) == 1);
            prevSeq = pi.seq;
            havePrev = 1;
            ++packetTotal;
        }
    }
    TASK_CHECK(packetTotal == 21);

    MP4Close(out);
    MP4Close(src);
    return 0;
}

static int case_baseline_shape_remap(void)
{
    const std::string srcPath = testPath("baseline-shape.mp4");
    const std::string outPath = testPath("baseline-shape-remap.mp4");
    TASK_CHECK(buildBaselineShape(srcPath));
    std::remove(outPath.c_str());

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcHint = firstHintTrack(src);
    TASK_CHECK(srcHint != MP4_INVALID_TRACK_ID);

    MP4FileHandle dst = MP4Create(outPath.c_str());
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);

    MP4TrackId media = MP4_INVALID_TRACK_ID, hint = MP4_INVALID_TRACK_ID;
    TASK_CHECK(MP4CopyHintedTrack(src, srcHint, dst, &media, &hint));
    TASK_CHECK(media != MP4_INVALID_TRACK_ID);
    TASK_CHECK(hint != MP4_INVALID_TRACK_ID);
    MP4Close(dst);
    MP4Close(src);

    MP4FileHandle out = MP4Read(outPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);
    media = firstVideoTrack(out);
    hint = firstHintTrack(out);
    TASK_CHECK(MP4GetNumberOfTracks(out) == 2);
    TASK_CHECK(MP4GetHintTrackReferenceTrackId(out, hint) == media);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, media) == 6);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, hint) == 8);

    // First output hint sample is the leading empty segment -> 0 packets.
    uint16_t cnt = 99;
    TASK_CHECK(MP4ReadRtpHint(out, hint, 1, &cnt));
    TASK_CHECK(cnt == 0);
    TASK_CHECK(MP4GetSampleDuration(out, hint, 1) == 50);

    // The headline remap: source hint 3 referenced media sample 4; in the
    // first occurrence ([3,4]) it lands on new media sample 2 and reads D.
    PacketInfo p2;
    TASK_CHECK(readRtpPacket(out, hint, 2, 1, p2));
    const uint8_t wantD[] = {'!', 'D'};
    TASK_CHECK(p2.payload.size() == 2);
    TASK_CHECK(std::memcmp(p2.payload.data(), wantD, 2) == 0);
    TASK_CHECK(MP4GetSampleTime(out, hint, 2) == 50);

    // The repeated occurrence of source hint 3 (output h7) also yields !D,
    // now bound to the second independent copy of media sample 4 (id 6).
    PacketInfo p7;
    TASK_CHECK(readRtpPacket(out, hint, 7, 1, p7));
    TASK_CHECK(p7.payload.size() == 2);
    TASK_CHECK(std::memcmp(p7.payload.data(), wantD, 2) == 0);
    TASK_CHECK(MP4GetSampleTime(out, hint, 7) == 500);

    // Source hint 1 (output h5) still yields !A at DTS 300.
    PacketInfo p5;
    TASK_CHECK(readRtpPacket(out, hint, 5, 1, p5));
    const uint8_t wantA[] = {'!', 'A'};
    TASK_CHECK(p5.payload.size() == 2);
    TASK_CHECK(std::memcmp(p5.payload.data(), wantA, 2) == 0);
    TASK_CHECK(MP4GetSampleTime(out, hint, 5) == 300);

    MP4Close(out);
    return 0;
}

static int case_avc1_config(void)
{
    const std::string srcPath = testPath("avc1-source.mp4");
    const std::string outPath = testPath("avc1-out.mp4");

    SourceSpec s;
    s.path = srcPath;
    s.avc1 = true;
    s.movieTs = 1000;
    s.trackTs = 1000;
    s.n = 4;
    s.dur.assign(4, 100);
    s.sps.assign(8, 0);
    s.sps[0] = 0x67;
    s.sps[1] = 0x42;
    s.sps[2] = 0x00;
    s.sps[3] = 0x1e;
    for (int i = 4; i < 8; ++i) s.sps[i] = static_cast<uint8_t>(0xA0 + i);
    s.pps.assign(5, 0);
    s.pps[0] = 0x68;
    s.pps[1] = 0xCE;
    s.pps[2] = 0x38;
    s.pps[3] = 0x80;
    s.pps[4] = 0x00;

    // Length-prefixed NAL units (avc1 sample format).
    for (uint32_t k = 1; k <= 4; ++k) {
        std::vector<uint8_t> sample;
        uint8_t nal[3] = {static_cast<uint8_t>(0x65),
                          static_cast<uint8_t>(k), 0x00};
        uint32_t nalLen = 3;
        sample.push_back(static_cast<uint8_t>((nalLen >> 24) & 0xFF));
        sample.push_back(static_cast<uint8_t>((nalLen >> 16) & 0xFF));
        sample.push_back(static_cast<uint8_t>((nalLen >> 8) & 0xFF));
        sample.push_back(static_cast<uint8_t>(nalLen & 0xFF));
        sample.insert(sample.end(), nal, nal + nalLen);
        s.media.push_back(sample);
    }
    s.edits.push_back(EditSpec{true, 0, 50});
    s.edits.push_back(EditSpec{false, 200, 200}); // [3,4]
    s.edits.push_back(EditSpec{false, 0, 200});   // [1,2]

    // Simple hint packets referencing each own sample.
    s.hintPackets.resize(4);
    for (uint32_t k = 1; k <= 4; ++k) {
        HintPacket pk;
        pk.marker = true;
        const uint8_t tag[] = {'V', static_cast<uint8_t>(k)};
        pk.instrs.push_back(makeImmediate(tag, 2));
        pk.instrs.push_back(makeMediaRef(k, 0, 4)); // length prefix + NAL first 4
        s.hintPackets[k - 1].push_back(pk);
    }

    TASK_CHECK(buildSourceFile(s));
    std::remove(outPath.c_str());

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcHint = firstHintTrack(src);
    MP4FileHandle dst = MP4Create(outPath.c_str());
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);
    MP4TrackId media = MP4_INVALID_TRACK_ID, hint = MP4_INVALID_TRACK_ID;
    TASK_CHECK(MP4CopyHintedTrack(src, srcHint, dst, &media, &hint));
    MP4Close(dst);
    MP4Close(src);

    MP4FileHandle out = MP4Read(outPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);
    media = firstVideoTrack(out);
    hint = firstHintTrack(out);
    TASK_CHECK(MP4GetTrackMediaDataName(out, media) != NULL &&
               std::strcmp(MP4GetTrackMediaDataName(out, media), "avc1") == 0);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, media) == 4); // 2 + 2
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, hint) == 5);    // blank + 4
    TASK_CHECK(MP4GetHintTrackReferenceTrackId(out, hint) == media);
    TASK_CHECK(MP4GetTrackNumberOfEdits(out, media) == 3);

    // avcC / SPS / PPS configuration is retained.
    uint8_t** seqHeaders = NULL;
    uint32_t* seqSizes = NULL;
    uint8_t** pictHeaders = NULL;
    uint32_t* pictSizes = NULL;
    TASK_CHECK(MP4GetTrackH264SeqPictHeaders(out, media, &seqHeaders,
                                              &seqSizes, &pictHeaders,
                                              &pictSizes));
    TASK_CHECK(seqHeaders != NULL && seqSizes != NULL);
    TASK_CHECK(pictHeaders != NULL && pictSizes != NULL);
    uint32_t seqCount = 0, pictCount = 0;
    while (seqSizes[seqCount] != 0) ++seqCount;
    while (pictSizes[pictCount] != 0) ++pictCount;
    TASK_CHECK(seqCount >= 1 && pictCount >= 1);
    bool spsFound = false, ppsFound = false;
    for (uint32_t i = 0; i < seqCount; ++i) {
        if (seqSizes[i] == s.sps.size() &&
            std::memcmp(seqHeaders[i], s.sps.data(), s.sps.size()) == 0)
            spsFound = true;
        free(seqHeaders[i]);
    }
    for (uint32_t i = 0; i < pictCount; ++i) {
        if (pictSizes[i] == s.pps.size() &&
            std::memcmp(pictHeaders[i], s.pps.data(), s.pps.size()) == 0)
            ppsFound = true;
        free(pictHeaders[i]);
    }
    free(seqHeaders); free(seqSizes); free(pictHeaders); free(pictSizes);
    TASK_CHECK(spsFound);
    TASK_CHECK(ppsFound);

    // Copied avc1 sample bytes match the occurrence order: dst samples
    // 1,2 <- src 3,4 ; dst 3,4 <- src 1,2.
    MP4FileHandle src2 = MP4Read(srcPath.c_str());
    MP4TrackId srcMedia = firstVideoTrack(src2);
    const uint32_t order[4] = {3, 4, 1, 2};
    for (uint32_t q = 1; q <= 4; ++q) {
        std::vector<uint8_t> got, want;
        TASK_CHECK(readSampleBytes(out, media, q, got));
        TASK_CHECK(readSampleBytes(src2, srcMedia, order[q - 1], want));
        TASK_CHECK(got == want);
    }
    MP4Close(src2);

    // The first output hint is the leading blank.
    uint16_t cnt = 0;
    TASK_CHECK(MP4ReadRtpHint(out, hint, 1, &cnt));
    TASK_CHECK(cnt == 0);
    // Output hint 2 corresponds to source hint 3: immediate 'V''\3' plus
    // the first 4 bytes of media sample 3 (its 4-byte length prefix).
    PacketInfo pi;
    TASK_CHECK(readRtpPacket(out, hint, 2, 0, pi));
    const uint8_t wantPayload[] = {'V', 0x03, 0x00, 0x00, 0x00, 0x03};
    TASK_CHECK(pi.payload.size() == sizeof(wantPayload));
    TASK_CHECK(std::memcmp(pi.payload.data(), wantPayload,
                           sizeof(wantPayload)) == 0);

    MP4Close(out);
    return 0;
}

static int case_seq_wrap(void)
{
    const std::string srcPath = testPath("seq-wrap-source.mp4");
    const std::string outPath = testPath("seq-wrap-out.mp4");

    SourceSpec s;
    s.path = srcPath;
    s.n = 3;
    s.dur.assign(3, 100);
    for (uint32_t k = 1; k <= 3; ++k) {
        s.media.push_back(std::vector<uint8_t>{static_cast<uint8_t>('X' + k),
                                                static_cast<uint8_t>(k)});
    }
    // Three hint samples each carrying 25000 empty packets: 75000 packets
    // total, crossing the 16-bit sequence wrap boundary once.
    s.hintPackets.resize(3);
    for (uint32_t h = 0; h < 3; ++h) {
        s.hintPackets[h].resize(25000);
        for (uint32_t i = 0; i < 25000; ++i) {
            HintPacket pk; // no instructions -> 12-byte packet header only
            s.hintPackets[h][i] = pk;
        }
    }
    TASK_CHECK(buildSourceFile(s));

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcHint = firstHintTrack(src);
    MP4FileHandle dst = MP4Create(outPath.c_str());
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);
    MP4TrackId media = MP4_INVALID_TRACK_ID, hint = MP4_INVALID_TRACK_ID;
    TASK_CHECK(MP4CopyHintedTrack(src, srcHint, dst, &media, &hint));
    MP4Close(dst);
    MP4Close(src);

    MP4FileHandle out = MP4Read(outPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);
    hint = firstHintTrack(out);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, hint) == 3);

    // White-box: raw sequence fields are the global counter mod 65536.
    uint64_t global = 0;
    for (uint32_t h = 1; h <= 3; ++h) {
        std::vector<uint8_t> blob;
        TASK_CHECK(readSampleBytes(out, hint, h, blob));
        RawHint rh;
        TASK_CHECK(parseRawHint(blob, rh));
        TASK_CHECK(rh.packetCount == 25000);
        for (size_t i = 0; i < rh.packets.size(); ++i) {
            TASK_CHECK(rh.packets[i].seq ==
                       static_cast<uint16_t>(global & 0xFFFF));
            ++global;
        }
    }
    TASK_CHECK(global == 75000);

    // Through the real reader, adjacent packet sequence differences are
    // continuous modulo 65536 even across the wrap and sample boundaries.
    // Load each large hint once; MP4ReadRtpPacket then uses the parsed
    // hint in memory (re-reading the hint per packet would be quadratic).
    int havePrev = 0;
    uint16_t prev = 0;
    uint64_t seen = 0;
    for (uint32_t h = 1; h <= 3; ++h) {
        uint16_t cnt = 0;
        TASK_CHECK(MP4ReadRtpHint(out, hint, h, &cnt));
        TASK_CHECK(cnt == 25000);
        for (uint16_t i = 0; i < cnt; ++i) {
            uint8_t* bytes = NULL;
            uint32_t nbytes = 0;
            TASK_CHECK(MP4ReadRtpPacket(out, hint, i, &bytes, &nbytes,
                                        0, true, false));
            TASK_CHECK(bytes != NULL && nbytes == 12);
            uint16_t seq = static_cast<uint16_t>((bytes[2] << 8) | bytes[3]);
            if (havePrev)
                TASK_CHECK(static_cast<uint16_t>(seq - prev) == 1);
            prev = seq;
            havePrev = 1;
            ++seen;
            MP4Free(bytes);
        }
    }
    TASK_CHECK(seen == 75000);

    MP4Close(out);
    return 0;
}

static int case_dst_existing_tracks(void)
{
    const std::string srcPath = testPath("existing-src.mp4");
    const std::string dstPath = testPath("existing-dst.mp4");
    TASK_CHECK(buildBaselineShape(srcPath));
    std::remove(dstPath.c_str());

    MP4FileHandle dst = MP4Create(dstPath.c_str());
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);

    // An unrelated pre-existing track with one sample.
    MP4TrackId oldTrack = MP4AddVideoTrack(dst, 1000, 100, 8, 8,
                                           MP4_MPEG4_VIDEO_TYPE);
    TASK_CHECK(oldTrack != MP4_INVALID_TRACK_ID);
    const uint8_t oldBytes[] = {0x7E, 0x7E, 0x01};
    TASK_CHECK(MP4WriteSample(dst, oldTrack, oldBytes, sizeof(oldBytes),
                              100, 0, true));

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcHint = firstHintTrack(src);

    MP4TrackId media = MP4_INVALID_TRACK_ID, hint = MP4_INVALID_TRACK_ID;
    TASK_CHECK(MP4CopyHintedTrack(src, srcHint, dst, &media, &hint));
    TASK_CHECK(media != MP4_INVALID_TRACK_ID && hint != MP4_INVALID_TRACK_ID);
    TASK_CHECK(MP4GetNumberOfTracks(dst) == 3);
    TASK_CHECK(MP4GetHintTrackReferenceTrackId(dst, hint) == media);

    // The pre-existing track is untouched at the atom-tree level; its
    // sample is verified after close/reopen (the library lazy-flushes
    // write chunk buffers at close and recomputes stsc on read).
    MP4Close(dst);
    MP4Close(src);

    // Reopen from disk and re-check the three tracks.
    MP4FileHandle out = MP4Read(dstPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);
    TASK_CHECK(MP4GetNumberOfTracks(out) == 3);

    // The pre-existing track (stable track id) and its sample are intact.
    std::vector<uint8_t> oldGot;
    TASK_CHECK(readSampleBytes(out, oldTrack, 1, oldGot));
    TASK_CHECK(oldGot.size() == sizeof(oldBytes));
    TASK_CHECK(std::memcmp(oldGot.data(), oldBytes, sizeof(oldBytes)) == 0);

    MP4TrackId outHint = firstHintTrack(out);
    TASK_CHECK(outHint != MP4_INVALID_TRACK_ID);
    MP4TrackId outMedia = MP4GetHintTrackReferenceTrackId(out, outHint);
    TASK_CHECK(outMedia != MP4_INVALID_TRACK_ID);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, outMedia) == 6);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, outHint) == 8);
    MP4Close(out);
    return 0;
}

static int case_no_edit_whole_track(void)
{
    const std::string srcPath = testPath("noedit-src.mp4");
    const std::string outPath = testPath("noedit-out.mp4");

    SourceSpec s;
    s.path = srcPath;
    s.n = 3;
    s.dur.assign(3, 100);
    for (uint32_t k = 1; k <= 3; ++k)
        s.media.push_back(std::vector<uint8_t>{static_cast<uint8_t>(0x50 + k),
                                                static_cast<uint8_t>(k)});
    // No edits: the whole track is copied once with identity mapping.
    s.hintPackets.resize(3);
    {
        HintPacket p0;
        const uint8_t e1[] = {0xE1, 0xE2};
        p0.instrs.push_back(makeSelfEmbed(1, e1, sizeof(e1)));
        HintPacket p1;
        p1.marker = true;
        const uint8_t tag[] = {'N'};
        p1.instrs.push_back(makeImmediate(tag, 1));
        p1.instrs.push_back(makeMediaRef(2, 0, 2)); // cross sample ref
        s.hintPackets[0].push_back(p0);
        s.hintPackets[0].push_back(p1);
    }
    {
        HintPacket p;
        const uint8_t e2[] = {0xF2};
        p.instrs.push_back(makeSelfEmbed(2, e2, sizeof(e2)));
        p.instrs.push_back(makeMediaRef(1, 0, 2)); // cross sample ref
        s.hintPackets[1].push_back(p);
    }
    {
        HintPacket p;
        p.marker = true;
        p.instrs.push_back(makeMediaRef(3, 0, 2));
        s.hintPackets[2].push_back(p);
    }
    TASK_CHECK(buildSourceFile(s));

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcHint = firstHintTrack(src);
    std::remove(outPath.c_str());
    MP4FileHandle dst = MP4Create(outPath.c_str());
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);
    MP4TrackId media = MP4_INVALID_TRACK_ID, hint = MP4_INVALID_TRACK_ID;
    TASK_CHECK(MP4CopyHintedTrack(src, srcHint, dst, &media, &hint));
    MP4Close(dst);
    MP4Close(src);

    MP4FileHandle out = MP4Read(outPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);
    media = firstVideoTrack(out);
    hint = firstHintTrack(out);
    TASK_CHECK(MP4GetNumberOfTracks(out) == 2);
    TASK_CHECK(MP4GetHintTrackReferenceTrackId(out, hint) == media);
    TASK_CHECK(MP4GetTrackNumberOfEdits(out, media) == 0);
    TASK_CHECK(MP4GetTrackNumberOfEdits(out, hint) == 0);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, media) == 3);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, hint) == 3);

    uint64_t tkMedia = 0, tkHint = 0;
    TASK_CHECK(integerProp(out, media, "tkhd.duration", tkMedia));
    TASK_CHECK(integerProp(out, hint, "tkhd.duration", tkHint));
    TASK_CHECK(tkMedia == 300 && tkHint == 300);

    // Media payloads and timing are copied in order.
    MP4FileHandle src2 = MP4Read(srcPath.c_str());
    MP4TrackId srcMedia = firstVideoTrack(src2);
    for (uint32_t q = 1; q <= 3; ++q) {
        std::vector<uint8_t> got, want;
        TASK_CHECK(readSampleBytes(out, media, q, got));
        TASK_CHECK(readSampleBytes(src2, srcMedia, q, want));
        TASK_CHECK(got == want);
        TASK_CHECK(MP4GetSampleTime(out, hint, q) == (q - 1) * 100);
    }
    MP4Close(src2);

    // Cross-reference payload through the real reader: hint 1 packet 1
    // assembles 'N' + media sample 2 bytes {0x52,0x02}.
    PacketInfo pi;
    TASK_CHECK(readRtpPacket(out, hint, 1, 1, pi));
    const uint8_t wantP1[] = {'N', 0x52, 0x02};
    TASK_CHECK(pi.payload.size() == sizeof(wantP1));
    TASK_CHECK(std::memcmp(pi.payload.data(), wantP1, sizeof(wantP1)) == 0);
    // Self-embedded bytes remain readable after the self sampleId rewrite.
    PacketInfo p0;
    TASK_CHECK(readRtpPacket(out, hint, 1, 0, p0));
    const uint8_t wantSelf[] = {0xE1, 0xE2};
    TASK_CHECK(p0.payload.size() == sizeof(wantSelf));
    TASK_CHECK(std::memcmp(p0.payload.data(), wantSelf, sizeof(wantSelf)) == 0);

    // White-box: with no edits the identity mapping keeps sample ids and
    // retargets self references to the same (unchanged) hint ids.
    struct IdCheck { uint32_t h; uint16_t pkt; size_t entry; uint8_t ref;
                     uint32_t sid; };
    const IdCheck checks[] = {
        {1, 0, 0, 0xFF, 1}, {1, 1, 1, 0x00, 2},
        {2, 0, 0, 0xFF, 2}, {2, 0, 1, 0x00, 1},
        {3, 0, 0, 0x00, 3},
    };
    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        std::vector<uint8_t> blob;
        TASK_CHECK(readSampleBytes(out, hint, checks[i].h, blob));
        RawHint rh;
        TASK_CHECK(parseRawHint(blob, rh));
        TASK_CHECK(checks[i].pkt < rh.packets.size());
        const RawPacket& pk = rh.packets[checks[i].pkt];
        TASK_CHECK(checks[i].entry < pk.entries.size());
        const RawEntry& e = pk.entries[checks[i].entry];
        TASK_CHECK(e.refIdx == checks[i].ref);
        TASK_CHECK(e.sampleNumber == checks[i].sid);
    }

    MP4Close(out);
    return 0;
}

// ---------------------------------------------------------------------------
// Group: clock
// ---------------------------------------------------------------------------

static int case_clock_exact_90k(void)
{
    const std::string srcPath = testPath("clock-90k-src.mp4");
    const std::string outPath = testPath("clock-90k-out.mp4");

    SourceSpec s;
    s.path = srcPath;
    s.movieTs = 1000;   // movie time base
    s.trackTs = 90000;  // media + hint time base
    s.n = 9;
    s.dur.assign(9, 15000);
    for (uint32_t k = 1; k <= 9; ++k)
        s.media.push_back(std::vector<uint8_t>{static_cast<uint8_t>(k),
                                                static_cast<uint8_t>(0x80 + k)});
    s.edits.push_back(EditSpec{true, 0, 500});     // gap -> 45000 track units
    s.edits.push_back(EditSpec{false, 30000, 500});// [3,5], span 45000
    s.edits.push_back(EditSpec{true, 0, 250});    // gap -> 22500
    s.edits.push_back(EditSpec{false, 0, 1500});  // [1,9], span 135000
    TASK_CHECK(buildSourceFile(s));

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcHint = firstHintTrack(src);

    std::remove(outPath.c_str());
    MP4FileHandle dst = MP4Create(outPath.c_str());
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);
    TASK_CHECK(MP4SetTimeScale(dst, 48000)); // destination movie base

    MP4TrackId media = MP4_INVALID_TRACK_ID, hint = MP4_INVALID_TRACK_ID;
    TASK_CHECK(MP4CopyHintedTrack(src, srcHint, dst, &media, &hint));
    MP4Close(dst);
    MP4Close(src);

    MP4FileHandle out = MP4Read(outPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);
    media = firstVideoTrack(out);
    hint = firstHintTrack(out);

    TASK_CHECK(MP4GetTrackNumberOfSamples(out, media) == 12);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, hint) == 14);

    // Output edit durations in the 48000 movie base.
    const uint64_t wantDur[4] = {24000, 24000, 12000, 72000};
    const uint64_t wantStart[4] = {0xFFFFFFFFULL, 0, 0xFFFFFFFFULL, 45000};
    for (uint32_t e = 1; e <= 4; ++e) {
        TASK_CHECK(MP4GetTrackEditDuration(out, media, e) == wantDur[e - 1]);
        uint64_t st = MP4GetTrackEditMediaStart(out, media, e);
        if (wantStart[e - 1] == 0xFFFFFFFFULL)
            TASK_CHECK(st == MP4_INVALID_TIMESTAMP || st == 0xFFFFFFFFULL);
        else
            TASK_CHECK(st == wantStart[e - 1]);
    }

    uint64_t tkMedia = 0, tkHint = 0;
    TASK_CHECK(integerProp(out, media, "tkhd.duration", tkMedia));
    TASK_CHECK(integerProp(out, hint, "tkhd.duration", tkHint));
    TASK_CHECK(tkMedia == 132000);
    TASK_CHECK(tkHint == 132000);

    // Hint DTS table in the 90000 track base (includes gaps exactly).
    const uint64_t wantDts[14] = {
        0, 45000, 60000, 75000, 90000, 112500, 127500, 142500,
        157500, 172500, 187500, 202500, 217500, 232500};
    const uint64_t wantDurHint[14] = {
        45000, 15000, 15000, 15000, 22500, 15000, 15000, 15000,
        15000, 15000, 15000, 15000, 15000, 15000};
    for (uint32_t h = 1; h <= 14; ++h) {
        TASK_CHECK(MP4GetSampleTime(out, hint, h) == wantDts[h - 1]);
        TASK_CHECK(MP4GetSampleDuration(out, hint, h) == wantDurHint[h - 1]);
    }

    // Media DTS table: occurrence A (src 3,4,5) then occurrence B (src 1..9).
    for (uint32_t q = 1; q <= 12; ++q) {
        TASK_CHECK(MP4GetSampleTime(out, media, q) ==
                   static_cast<MP4Timestamp>((q - 1) * 15000));
        TASK_CHECK(MP4GetSampleDuration(out, media, q) == 15000);
    }

    // RTP header timestamps track the hint sample DTS with the library's
    // random start offset.
    MP4Timestamp base = MP4GetRtpTimestampStart(out, hint);
    PacketInfo pi2, pi6;
    TASK_CHECK(readRtpPacket(out, hint, 2, 0, pi2));
    TASK_CHECK(pi2.timestamp ==
               static_cast<uint32_t>((base + 45000) & 0xFFFFFFFFULL));
    TASK_CHECK(readRtpPacket(out, hint, 6, 0, pi6));
    TASK_CHECK(pi6.timestamp ==
               static_cast<uint32_t>((base + 112500) & 0xFFFFFFFFULL));

    MP4Close(out);
    return 0;
}

static int case_clock_reverse_ratio(void)
{
    const std::string srcPath = testPath("clock-reverse-src.mp4");
    const std::string outPath = testPath("clock-reverse-out.mp4");

    SourceSpec s;
    s.path = srcPath;
    s.movieTs = 90000;  // high movie base
    s.trackTs = 1000;   // low track base
    s.n = 4;
    s.dur.assign(4, 100);
    for (uint32_t k = 1; k <= 4; ++k)
        s.media.push_back(std::vector<uint8_t>{static_cast<uint8_t>('R' + k),
                                                static_cast<uint8_t>(k)});
    // D values are exact multiples of 90 so D*1000/90000 is integral.
    s.edits.push_back(EditSpec{true, 0, 900});    // -> 10 track units
    s.edits.push_back(EditSpec{false, 0, 18000}); // [1,2] -> 200
    s.edits.push_back(EditSpec{true, 0, 900});    // -> 10
    s.edits.push_back(EditSpec{false, 200, 18000}); // [3,4] -> 200
    TASK_CHECK(buildSourceFile(s));

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcHint = firstHintTrack(src);
    std::remove(outPath.c_str());
    MP4FileHandle dst = MP4Create(outPath.c_str()); // default movie ts 1000
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);

    MP4TrackId media = MP4_INVALID_TRACK_ID, hint = MP4_INVALID_TRACK_ID;
    TASK_CHECK(MP4CopyHintedTrack(src, srcHint, dst, &media, &hint));
    MP4Close(dst);
    MP4Close(src);

    MP4FileHandle out = MP4Read(outPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);
    media = firstVideoTrack(out);
    hint = firstHintTrack(out);

    const uint64_t wantDur[4] = {10, 200, 10, 200};
    const uint64_t wantStart[4] = {0xFFFFFFFFULL, 0, 0xFFFFFFFFULL, 200};
    for (uint32_t e = 1; e <= 4; ++e) {
        TASK_CHECK(MP4GetTrackEditDuration(out, media, e) == wantDur[e - 1]);
        uint64_t st = MP4GetTrackEditMediaStart(out, media, e);
        if (wantStart[e - 1] == 0xFFFFFFFFULL)
            TASK_CHECK(st == MP4_INVALID_TIMESTAMP || st == 0xFFFFFFFFULL);
        else
            TASK_CHECK(st == wantStart[e - 1]);
    }
    uint64_t tk = 0;
    TASK_CHECK(integerProp(out, media, "tkhd.duration", tk));
    TASK_CHECK(tk == 420);
    TASK_CHECK(integerProp(out, hint, "tkhd.duration", tk));
    TASK_CHECK(tk == 420);

    const uint64_t wantDts[6] = {0, 10, 110, 210, 220, 320};
    const uint64_t wantDurHint[6] = {10, 100, 100, 10, 100, 100};
    for (uint32_t h = 1; h <= 6; ++h) {
        TASK_CHECK(MP4GetSampleTime(out, hint, h) == wantDts[h - 1]);
        TASK_CHECK(MP4GetSampleDuration(out, hint, h) == wantDurHint[h - 1]);
    }
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, media) == 4);
    TASK_CHECK(MP4GetTrackNumberOfSamples(out, hint) == 6);

    MP4Close(out);
    return 0;
}

static int case_clock_three_bases(void)
{
    const std::string srcPath = testPath("clock-48k-src.mp4");
    const std::string outPath = testPath("clock-90k-dst-out.mp4");

    SourceSpec s;
    s.path = srcPath;
    s.movieTs = 48000; // source movie base
    s.trackTs = 1000;  // track base
    s.n = 4;
    s.dur.assign(4, 48); // 48 track units == 2304 movie units at 48k
    for (uint32_t k = 1; k <= 4; ++k)
        s.media.push_back(std::vector<uint8_t>{static_cast<uint8_t>(k),
                                                static_cast<uint8_t>(0x40 + k)});
    s.edits.push_back(EditSpec{true, 0, 2304});    // gap -> 48 track units
    s.edits.push_back(EditSpec{false, 0, 4608});  // [1,2] -> 96
    s.edits.push_back(EditSpec{true, 0, 2304});   // gap -> 48
    s.edits.push_back(EditSpec{false, 96, 4608});// [3,4] -> 96
    TASK_CHECK(buildSourceFile(s));

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId srcHint = firstHintTrack(src);
    std::remove(outPath.c_str());
    MP4FileHandle dst = MP4Create(outPath.c_str());
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);
    TASK_CHECK(MP4SetTimeScale(dst, 90000)); // destination movie base

    MP4TrackId media = MP4_INVALID_TRACK_ID, hint = MP4_INVALID_TRACK_ID;
    TASK_CHECK(MP4CopyHintedTrack(src, srcHint, dst, &media, &hint));
    MP4Close(dst);
    MP4Close(src);

    MP4FileHandle out = MP4Read(outPath.c_str());
    TASK_CHECK(out != MP4_INVALID_FILE_HANDLE);
    media = firstVideoTrack(out);
    hint = firstHintTrack(out);

    // Output edit durations converted track(1000) -> dst movie(90000):
    // 48 -> 4320, 96 -> 8640.
    const uint64_t wantDur[4] = {4320, 8640, 4320, 8640};
    for (uint32_t e = 1; e <= 4; ++e)
        TASK_CHECK(MP4GetTrackEditDuration(out, media, e) == wantDur[e - 1]);
    uint64_t tk = 0;
    TASK_CHECK(integerProp(out, media, "tkhd.duration", tk));
    TASK_CHECK(tk == 25920);
    TASK_CHECK(integerProp(out, hint, "tkhd.duration", tk));
    TASK_CHECK(tk == 25920);

    const uint64_t wantDts[6] = {0, 48, 96, 144, 192, 240};
    for (uint32_t h = 1; h <= 6; ++h)
        TASK_CHECK(MP4GetSampleTime(out, hint, h) == wantDts[h - 1]);

    MP4Close(out);
    return 0;
}

// ---------------------------------------------------------------------------
// Group: reject_compat
// ---------------------------------------------------------------------------

static bool callAndExpectReject(const std::string& srcPath,
                                const std::string& dstPath,
                                bool addExistingTrack,
                                uint32_t expectedTracksAfter)
{
    MP4FileHandle src = MP4Read(srcPath.c_str());
    if (src == MP4_INVALID_FILE_HANDLE)
        return false;
    MP4TrackId srcHint = firstHintTrack(src);

    std::remove(dstPath.c_str());
    MP4FileHandle dst = MP4Create(dstPath.c_str());
    if (dst == MP4_INVALID_FILE_HANDLE) {
        MP4Close(src);
        return false;
    }

    MP4TrackId oldTrack = MP4_INVALID_TRACK_ID;
    const uint8_t oldBytes[] = {0x11, 0x22, 0x33, 0x44};
    if (addExistingTrack) {
        oldTrack = MP4AddVideoTrack(dst, 1000, 100, 8, 8,
                                    MP4_MPEG4_VIDEO_TYPE);
        if (oldTrack == MP4_INVALID_TRACK_ID) {
            MP4Close(dst); MP4Close(src);
            return false;
        }
        if (!MP4WriteSample(dst, oldTrack, oldBytes, sizeof(oldBytes),
                             100, 0, true)) {
            MP4Close(dst); MP4Close(src);
            return false;
        }
    }

    MP4TrackId mediaOut = 12345, hintOut = 67890; // sentinel to check reset
    bool ok = MP4CopyHintedTrack(src, srcHint, dst, &mediaOut, &hintOut);

    bool rejected = !ok &&
                    mediaOut == MP4_INVALID_TRACK_ID &&
                    hintOut == MP4_INVALID_TRACK_ID;
    bool trackCountOk = MP4GetNumberOfTracks(dst) == expectedTracksAfter;

    // Close and reopen so all write chunk buffers are finalized and the
    // sample tables are recomputed from disk; then verify the pre-existing
    // track's sample is still intact.
    MP4Close(dst);
    MP4Close(src);

    bool oldIntact = true;
    if (addExistingTrack) {
        MP4FileHandle chk = MP4Read(dstPath.c_str());
        if (chk == MP4_INVALID_FILE_HANDLE)
            return false;
        oldIntact = MP4GetNumberOfTracks(chk) == expectedTracksAfter;
        std::vector<uint8_t> got;
        oldIntact = oldIntact && readSampleBytes(chk, oldTrack, 1, got) &&
                    got.size() == sizeof(oldBytes) &&
                    std::memcmp(got.data(), oldBytes, sizeof(oldBytes)) == 0;
        MP4Close(chk);
    }
    return rejected && trackCountOk && oldIntact;
}

static int case_reject_bad_ref(void)
{
    // Scenario 1: a media reference to a non-existent sample id.
    {
        const std::string srcPath = testPath("reject-badid-src.mp4");
        SourceSpec s;
        s.path = srcPath;
        s.n = 3;
        s.dur.assign(3, 100);
        for (uint32_t k = 1; k <= 3; ++k)
            s.media.push_back(std::vector<uint8_t>{uint8_t('a' + k),
                                                    uint8_t(k)});
        s.hintPackets.resize(3);
        for (uint32_t k = 1; k <= 3; ++k) {
            HintPacket pk;
            if (k == 2)
                pk.instrs.push_back(makeMediaRef(99, 0, 1)); // bad id
            else
                pk.instrs.push_back(makeMediaRef(k, 0, 1));
            s.hintPackets[k - 1].push_back(pk);
        }
        TASK_CHECK(buildSourceFile(s));
        TASK_CHECK(callAndExpectReject(srcPath,
                                      testPath("reject-badid-dst.mp4"),
                                      true, 1));
    }

    // Scenario 2: reference leaves the edit occurrence segment.  hint 3 is
    // emitted by [1,2,3] and [3,4]; referencing sample 4 is valid only in
    // the second occurrence.
    {
        const std::string srcPath = testPath("reject-segment-src.mp4");
        SourceSpec s;
        s.path = srcPath;
        s.n = 4;
        s.dur.assign(4, 100);
        for (uint32_t k = 1; k <= 4; ++k)
            s.media.push_back(std::vector<uint8_t>{uint8_t('A' + k),
                                                    uint8_t(k)});
        s.edits.push_back(EditSpec{false, 0, 300});   // [1,2,3]
        s.edits.push_back(EditSpec{false, 200, 200});  // [3,4]
        s.hintPackets.resize(4);
        for (uint32_t k = 1; k <= 4; ++k) {
            HintPacket pk;
            if (k == 3)
                pk.instrs.push_back(makeMediaRef(4, 0, 1)); // out of [1,3]
            else
                pk.instrs.push_back(makeMediaRef(k, 0, 1));
            s.hintPackets[k - 1].push_back(pk);
        }
        TASK_CHECK(buildSourceFile(s));
        TASK_CHECK(callAndExpectReject(srcPath,
                                      testPath("reject-segment-dst.mp4"),
                                      false, 0));
    }

    // Scenario 3: trackRefIndex 255 pointing at a different hint sample.
    {
        const std::string srcPath = testPath("reject-crossself-src.mp4");
        SourceSpec s;
        s.path = srcPath;
        s.n = 3;
        s.dur.assign(3, 100);
        for (uint32_t k = 1; k <= 3; ++k)
            s.media.push_back(std::vector<uint8_t>{uint8_t('x' + k),
                                                    uint8_t(k)});
        s.hintPackets.resize(3);
        for (uint32_t k = 1; k <= 3; ++k) {
            HintPacket pk;
            HintInstr self;
            self.type = 2;
            self.refIdx = 0xFF;
            self.sampleNumber = 5; // not the current hint sample id
            self.length = 1;
            self.sampleOffset = 0;
            pk.instrs.push_back(self);
            s.hintPackets[k - 1].push_back(pk);
        }
        TASK_CHECK(buildSourceFile(s));
        TASK_CHECK(callAndExpectReject(srcPath,
                                      testPath("reject-crossself-dst.mp4"),
                                      false, 0));
    }

    return 0;
}

static int case_reject_unsupported(void)
{
    const std::string srcPath = testPath("reject-unsupported-src.mp4");
    SourceSpec s;
    s.path = srcPath;
    s.n = 4;
    s.dur.assign(4, 100);
    for (uint32_t k = 1; k <= 4; ++k)
        s.media.push_back(std::vector<uint8_t>{uint8_t('z' + k),
                                                uint8_t(k)});
    s.hintBlobs.resize(4);

    // h1: sample-description instruction (type 3).
    {
        BlobWriter w;
        w.u16(1); w.u16(0);           // hint header, one packet
        w.u32(0);                     // xmit
        w.u8(0); w.u8(0x60);          // flags, M=0 pt=96
        w.u16(0);                     // seq
        w.u16(0);                     // flags2
        w.u16(1);                     // entryCount
        w.u8(3);                      // type = sample description
        w.u8(0);                      // trackRefIndex
        w.u16(4);                     // length
        w.u32(1);                     // sampleDescriptionIndex
        w.u32(0);                     // sampleDescriptionOffset
        w.u32(0);                     // reserved
        s.hintBlobs[0] = w.b;
    }
    // h2: reference to another track (refIndex 5).
    {
        std::vector<HintPacket> pk;
        HintPacket p;
        HintInstr in = makeMediaRef(1, 0, 1);
        in.refIdx = 5;
        p.instrs.push_back(in);
        pk.push_back(p);
        s.hintBlobs[1] = buildHintBlob(pk);
    }
    // h3: non-trivial block layout (bytesPerBlock=2).
    {
        std::vector<HintPacket> pk;
        HintPacket p;
        HintInstr in = makeMediaRef(1, 0, 1);
        in.bytesPerBlock = 2;
        p.instrs.push_back(in);
        pk.push_back(p);
        s.hintBlobs[2] = buildHintBlob(pk);
    }
    // h4: truncated packet header.
    {
        BlobWriter w;
        w.u16(1); w.u16(0);
        w.u32(0); w.u8(0); w.u8(0x60); // only 6 of 12 packet header bytes
        s.hintBlobs[3] = w.b;
    }

    TASK_CHECK(buildSourceFile(s));
    TASK_CHECK(callAndExpectReject(srcPath,
                                  testPath("reject-unsupported-dst.mp4"),
                                  true, 1));
    return 0;
}

static int case_reject_clock(void)
{
    // Non-divisible movie->track conversion: 100 movie units at 90000
    // movie ts / 1000 track ts => 100*1000/90000 is not integral.
    {
        const std::string srcPath = testPath("reject-clock-div-src.mp4");
        SourceSpec s;
        s.path = srcPath;
        s.movieTs = 90000;
        s.trackTs = 1000;
        s.n = 4;
        s.dur.assign(4, 100);
        for (uint32_t k = 1; k <= 4; ++k)
            s.media.push_back(std::vector<uint8_t>{uint8_t('c' + k),
                                                    uint8_t(k)});
        s.edits.push_back(EditSpec{false, 0, 100});
        TASK_CHECK(buildSourceFile(s));
        TASK_CHECK(callAndExpectReject(srcPath,
                                      testPath("reject-clock-div-dst.mp4"),
                                      false, 0));
    }

    // Exact conversion but the segment end does not land on a sample
    // boundary (100 movie units at 1000/90000 -> 9000 track units while
    // samples are 3000 units long and only two exist in range).
    {
        const std::string srcPath = testPath("reject-clock-align-src.mp4");
        SourceSpec s;
        s.path = srcPath;
        s.movieTs = 1000;
        s.trackTs = 90000;
        s.n = 2;
        s.dur.assign(2, 3000);
        for (uint32_t k = 1; k <= 2; ++k)
            s.media.push_back(std::vector<uint8_t>{uint8_t('d' + k),
                                                    uint8_t(k)});
        s.edits.push_back(EditSpec{false, 0, 100});
        TASK_CHECK(buildSourceFile(s));
        TASK_CHECK(callAndExpectReject(srcPath,
                                      testPath("reject-clock-align-dst.mp4"),
                                      true, 1));
    }

    return 0;
}

static int case_reject_all_blank(void)
{
    const std::string srcPath = testPath("reject-blank-src.mp4");
    SourceSpec s;
    s.path = srcPath;
    s.n = 4;
    s.dur.assign(4, 100);
    for (uint32_t k = 1; k <= 4; ++k)
        s.media.push_back(std::vector<uint8_t>{uint8_t('b' + k),
                                                uint8_t(k)});
    s.edits.push_back(EditSpec{true, 0, 100});
    s.edits.push_back(EditSpec{true, 0, 200});
    TASK_CHECK(buildSourceFile(s));
    TASK_CHECK(callAndExpectReject(srcPath,
                                  testPath("reject-blank-dst.mp4"),
                                  true, 1));
    return 0;
}

static int case_reject_arguments(void)
{
    const std::string srcPath = testPath("args-src.mp4");
    TASK_CHECK(buildBaselineShape(srcPath));

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId hint = firstHintTrack(src);

    std::string dstPath = testPath("args-dst.mp4");
    std::remove(dstPath.c_str());
    MP4FileHandle dst = MP4Create(dstPath.c_str());
    TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);

    MP4TrackId m = 1, h = 2;
    TASK_CHECK(!MP4CopyHintedTrack(MP4_INVALID_FILE_HANDLE, hint, dst,
                                   &m, &h));
    TASK_CHECK(m == MP4_INVALID_TRACK_ID && h == MP4_INVALID_TRACK_ID);

    m = 1; h = 2;
    TASK_CHECK(!MP4CopyHintedTrack(src, MP4_INVALID_TRACK_ID, dst,
                                   &m, &h));
    TASK_CHECK(m == MP4_INVALID_TRACK_ID && h == MP4_INVALID_TRACK_ID);

    TASK_CHECK(!MP4CopyHintedTrack(src, hint, dst, NULL, &h));
    TASK_CHECK(!MP4CopyHintedTrack(src, hint, dst, &m, NULL));

    // Same handle for src and dst is outside the contract.
    m = 1; h = 2;
    TASK_CHECK(!MP4CopyHintedTrack(src, hint, src, &m, &h));
    TASK_CHECK(m == MP4_INVALID_TRACK_ID && h == MP4_INVALID_TRACK_ID);

    // No tracks were created in dst by any rejected call.
    TASK_CHECK(MP4GetNumberOfTracks(dst) == 0);

    MP4Close(dst);
    MP4Close(src);
    return 0;
}

static int case_compat_legacy_paths(void)
{
    const std::string srcPath = testPath("compat-src.mp4");

    // Source with a plain (non-empty) edit list for applyEdits testing.
    {
        SourceSpec s;
        s.path = srcPath;
        s.n = 3;
        s.dur.assign(3, 100);
        for (uint32_t k = 1; k <= 3; ++k)
            s.media.push_back(std::vector<uint8_t>{uint8_t('L' + k),
                                                    uint8_t(k)});
        s.edits.push_back(EditSpec{false, 100, 200}); // presents samples 2,3
        TASK_CHECK(buildSourceFile(s));
    }

    MP4FileHandle src = MP4Read(srcPath.c_str());
    TASK_CHECK(src != MP4_INVALID_FILE_HANDLE);
    MP4TrackId media = firstVideoTrack(src);
    MP4TrackId hint = firstHintTrack(src);
    TASK_CHECK(media != MP4_INVALID_TRACK_ID);
    TASK_CHECK(hint != MP4_INVALID_TRACK_ID);

    // MP4CopyTrack without edits copies the whole track.
    {
        const std::string dstPath = testPath("compat-copy.mp4");
        std::remove(dstPath.c_str());
        MP4FileHandle dst = MP4Create(dstPath.c_str());
        TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);
        MP4TrackId cm = MP4CopyTrack(src, media, dst, false);
        TASK_CHECK(cm != MP4_INVALID_TRACK_ID);
        TASK_CHECK(MP4GetTrackNumberOfSamples(dst, cm) == 3);
        MP4TrackId ch = MP4CloneTrack(src, hint, dst, cm);
        TASK_CHECK(ch != MP4_INVALID_TRACK_ID);
        TASK_CHECK(MP4GetHintTrackReferenceTrackId(dst, ch) == cm);
        // MP4CloneTrack creates the empty hint skeleton; the classic usage
        // copies the hint samples separately (same as task_support/baseline).
        TASK_CHECK(MP4GetTrackNumberOfSamples(dst, ch) == 0);
        for (uint32_t i = 1; i <= 3; ++i)
            TASK_CHECK(MP4CopySample(src, hint, i, dst, ch));
        TASK_CHECK(MP4GetTrackNumberOfSamples(dst, ch) == 3);
        MP4Close(dst);

        MP4FileHandle reopen = MP4Read(dstPath.c_str());
        TASK_CHECK(reopen != MP4_INVALID_FILE_HANDLE);
        MP4TrackId rm = firstVideoTrack(reopen);
        MP4TrackId rh = firstHintTrack(reopen);
        TASK_CHECK(MP4GetNumberOfTracks(reopen) == 2);
        TASK_CHECK(MP4GetHintTrackReferenceTrackId(reopen, rh) == rm);
        TASK_CHECK(MP4GetTrackNumberOfSamples(reopen, rm) == 3);
        TASK_CHECK(MP4GetTrackNumberOfSamples(reopen, rh) == 3);
        std::vector<uint8_t> got;
        TASK_CHECK(readSampleBytes(reopen, rm, 1, got));
        const uint8_t want[] = {'M', 1};
        TASK_CHECK(got.size() == 2 &&
                   std::memcmp(got.data(), want, 2) == 0);
        MP4Close(reopen);
    }

    // MP4CopyTrack with applyEdits honors the existing edit mapping.
    // Note: the legacy MP4CopyTrack edit loop advances its timeline cursor
    // and tests the segment end before copying the next sample, so an edit
    // whose duration ends exactly on a sample boundary copies the samples
    // reached before that final boundary check.  We assert the historical
    // behavior (the edit at mediaTime 100 selects source sample 2 first)
    // rather than changing the legacy API.
    {
        const std::string dstPath = testPath("compat-edited.mp4");
        std::remove(dstPath.c_str());
        MP4FileHandle dst = MP4Create(dstPath.c_str());
        TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);
        MP4TrackId cm = MP4CopyTrack(src, media, dst, true);
        TASK_CHECK(cm != MP4_INVALID_TRACK_ID);
        TASK_CHECK(MP4GetTrackNumberOfSamples(dst, cm) == 1);
        MP4Close(dst);

        MP4FileHandle reopen = MP4Read(dstPath.c_str());
        TASK_CHECK(reopen != MP4_INVALID_FILE_HANDLE);
        MP4TrackId rm = firstVideoTrack(reopen);
        TASK_CHECK(rm != MP4_INVALID_TRACK_ID);
        TASK_CHECK(MP4GetTrackNumberOfSamples(reopen, rm) == 1);
        std::vector<uint8_t> first;
        TASK_CHECK(readSampleBytes(reopen, rm, 1, first));
        const uint8_t want2[] = {'N', 2}; // edit mediaTime=100 -> sample 2
        TASK_CHECK(first.size() == 2 &&
                   std::memcmp(first.data(), want2, 2) == 0);
        MP4Close(reopen);
    }

    // MP4CloneTrack of a video track without a hint reference still works.
    {
        const std::string dstPath = testPath("compat-clone.mp4");
        std::remove(dstPath.c_str());
        MP4FileHandle dst = MP4Create(dstPath.c_str());
        TASK_CHECK(dst != MP4_INVALID_FILE_HANDLE);
        MP4TrackId cm = MP4CloneTrack(src, media, dst);
        TASK_CHECK(cm != MP4_INVALID_TRACK_ID);
        TASK_CHECK(MP4GetTrackNumberOfSamples(dst, cm) == 0); // clone only
        MP4Close(dst);
    }

    MP4Close(src);
    return 0;
}

// ---------------------------------------------------------------------------
// Case registry (consumed by task_support/driver.c)
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"occurrence", "rich_example_pipeline",      case_rich_example_pipeline},
    {"occurrence", "baseline_shape_remap",       case_baseline_shape_remap},
    {"occurrence", "avc1_config",                case_avc1_config},
    {"occurrence", "sequence_wrap",              case_seq_wrap},
    {"occurrence", "dst_existing_tracks",       case_dst_existing_tracks},
    {"occurrence", "no_edit_whole_track",       case_no_edit_whole_track},

    {"clock",       "exact_90k_track_base",      case_clock_exact_90k},
    {"clock",       "reverse_ratio_90k_movie",   case_clock_reverse_ratio},
    {"clock",       "three_bases_48k_to_90k",    case_clock_three_bases},

    {"reject_compat", "bad_reference_preflight", case_reject_bad_ref},
    {"reject_compat", "unsupported_hint_struct", case_reject_unsupported},
    {"reject_compat", "nondivisible_clock",      case_reject_clock},
    {"reject_compat", "all_blank_input",         case_reject_all_blank},
    {"reject_compat", "bad_arguments",           case_reject_arguments},
    {"reject_compat", "legacy_copy_clone",       case_compat_legacy_paths},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
