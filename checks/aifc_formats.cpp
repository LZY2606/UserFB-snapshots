//=======================================================================
// AIFF-C ('sowt' / 'fl32') conformance cases.
//
// The files fed to the library in the first normal case are assembled
// byte by byte here, so the difference in sample interpretation between
// the two compression codes is proven without relying on any writing
// code of the library under test.
//
// This translation unit provides no main(): task_review/driver.c supplies
// one and drives the cases registered below.
//=======================================================================

#include "task_review/check.h"
#include "AudioFile.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace
{

//------------------------------------------------------------
// byte helpers
//------------------------------------------------------------
void putBe16 (std::vector<uint8_t>& v, uint16_t x)
{
    v.push_back (static_cast<uint8_t> ((x >> 8) & 0xFF));
    v.push_back (static_cast<uint8_t> (x & 0xFF));
}

void putBe32 (std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back (static_cast<uint8_t> ((x >> 24) & 0xFF));
    v.push_back (static_cast<uint8_t> ((x >> 16) & 0xFF));
    v.push_back (static_cast<uint8_t> ((x >> 8) & 0xFF));
    v.push_back (static_cast<uint8_t> (x & 0xFF));
}

void putLe16 (std::vector<uint8_t>& v, uint16_t x)
{
    v.push_back (static_cast<uint8_t> (x & 0xFF));
    v.push_back (static_cast<uint8_t> ((x >> 8) & 0xFF));
}

void putLe32 (std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back (static_cast<uint8_t> (x & 0xFF));
    v.push_back (static_cast<uint8_t> ((x >> 8) & 0xFF));
    v.push_back (static_cast<uint8_t> ((x >> 16) & 0xFF));
    v.push_back (static_cast<uint8_t> ((x >> 24) & 0xFF));
}

uint16_t be16At (const std::vector<uint8_t>& v, size_t i)
{
    return static_cast<uint16_t> ((static_cast<uint32_t> (v[i]) << 8) | v[i + 1]);
}

uint32_t be32At (const std::vector<uint8_t>& v, size_t i)
{
    return (static_cast<uint32_t> (v[i]) << 24)
         | (static_cast<uint32_t> (v[i + 1]) << 16)
         | (static_cast<uint32_t> (v[i + 2]) << 8)
         | static_cast<uint32_t> (v[i + 3]);
}

uint32_t le32At (const std::vector<uint8_t>& v, size_t i)
{
    return static_cast<uint32_t> (v[i])
         | (static_cast<uint32_t> (v[i + 1]) << 8)
         | (static_cast<uint32_t> (v[i + 2]) << 16)
         | (static_cast<uint32_t> (v[i + 3]) << 24);
}

void putTag (std::vector<uint8_t>& v, const char* id)
{
    v.insert (v.end(), id, id + 4);
}

void appendChunk (std::vector<uint8_t>& v, const char* id, const std::vector<uint8_t>& body)
{
    v.insert (v.end(), id, id + 4);
    putBe32 (v, static_cast<uint32_t> (body.size()));
    v.insert (v.end(), body.begin(), body.end());

    // IFF chunks are word aligned, odd bodies get one pad byte
    if (body.size() & 1u)
        v.push_back (0);
}

int findChunk (const std::vector<uint8_t>& v, const char* id, bool bigEndian)
{
    int i = 12;

    while (i + 8 <= static_cast<int> (v.size()))
    {
        if (std::memcmp (&v[i], id, 4) == 0)
            return i;

        int32_t chunkSize = bigEndian
            ? static_cast<int32_t> (be32At (v, static_cast<size_t> (i + 4)))
            : static_cast<int32_t> (le32At (v, static_cast<size_t> (i + 4)));

        i += 8 + chunkSize + (bigEndian ? (chunkSize & 1) : 0);
    }

    return -1;
}

//------------------------------------------------------------
// sample byte builders
//------------------------------------------------------------
std::vector<uint8_t> leI16 (int16_t x)
{
    return {static_cast<uint8_t> (x & 0xFF), static_cast<uint8_t> ((x >> 8) & 0xFF)};
}

std::vector<uint8_t> leI24 (int32_t x)
{
    x &= 0xFFFFFF;
    return {static_cast<uint8_t> (x & 0xFF),
            static_cast<uint8_t> ((x >> 8) & 0xFF),
            static_cast<uint8_t> ((x >> 16) & 0xFF)};
}

std::vector<uint8_t> leI32 (int32_t x)
{
    return {static_cast<uint8_t> (x & 0xFF),
            static_cast<uint8_t> ((x >> 8) & 0xFF),
            static_cast<uint8_t> ((x >> 16) & 0xFF),
            static_cast<uint8_t> ((x >> 24) & 0xFF)};
}

std::vector<uint8_t> beF32 (float x)
{
    uint32_t word;
    std::memcpy (&word, &x, sizeof (word));
    return {static_cast<uint8_t> ((word >> 24) & 0xFF),
            static_cast<uint8_t> ((word >> 16) & 0xFF),
            static_cast<uint8_t> ((word >> 8) & 0xFF),
            static_cast<uint8_t> (word & 0xFF)};
}

//------------------------------------------------------------
// hand assembled AIFF-C files
//------------------------------------------------------------
// 80-bit extended sample rate encoding for 48 kHz / 44.1 kHz
const uint8_t kRate48000[10] = {0x40, 0x0E, 0xBB, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t kRate44100[10] = {0x40, 0x0E, 0xAC, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

struct AifcOptions
{
    int channels = 1;
    int frames = 1;
    int bitDepth = 32;
    const char* code = "fl32";
    std::string compressionName = "hand-built";
    int ssndOffset = 0;
    int ssndBlockSize = 0;
    std::vector<uint8_t> sound;
    uint32_t version = 0xA2805140u;
    bool includeVersionChunk = true;
    std::vector<uint8_t> pascalOverride; // when non-empty, used verbatim in COMM
    std::vector<uint8_t> extraChunk;     // full chunk bytes, placed before SSND
};

std::vector<uint8_t> buildAifc (const AifcOptions& o)
{
    std::vector<uint8_t> v;

    putTag (v, "FORM");
    v.push_back (0); v.push_back (0); v.push_back (0); v.push_back (0); // FORM size patched later
    putTag (v, "AIFC");

    if (o.includeVersionChunk)
    {
        std::vector<uint8_t> fverBody;
        putBe32 (fverBody, o.version);
        appendChunk (v, "FVER", fverBody);
    }

    // COMM chunk
    std::vector<uint8_t> commBody;
    putBe16 (commBody, static_cast<uint16_t> (o.channels));
    putBe32 (commBody, static_cast<uint32_t> (o.frames));
    putBe16 (commBody, static_cast<uint16_t> (o.bitDepth));
    commBody.insert (commBody.end(), kRate48000, kRate48000 + 10);
    commBody.insert (commBody.end(), o.code, o.code + 4);

    if (! o.pascalOverride.empty())
    {
        commBody.insert (commBody.end(), o.pascalOverride.begin(), o.pascalOverride.end());
    }
    else
    {
        commBody.push_back (static_cast<uint8_t> (o.compressionName.size()));
        commBody.insert (commBody.end(), o.compressionName.begin(), o.compressionName.end());

        if ((o.compressionName.size() + 1) & 1u)
            commBody.push_back (0);
    }

    appendChunk (v, "COMM", commBody);

    if (! o.extraChunk.empty())
        v.insert (v.end(), o.extraChunk.begin(), o.extraChunk.end());

    // SSND chunk
    std::vector<uint8_t> ssndBody;
    putBe32 (ssndBody, static_cast<uint32_t> (o.ssndOffset));
    putBe32 (ssndBody, static_cast<uint32_t> (o.ssndBlockSize));

    for (int i = 0; i < o.ssndOffset; ++i)
        ssndBody.push_back (0xAA); // offset area must never be read as sound

    ssndBody.insert (ssndBody.end(), o.sound.begin(), o.sound.end());
    appendChunk (v, "SSND", ssndBody);

    const uint32_t formSize = static_cast<uint32_t> (v.size() - 8);
    v[4] = static_cast<uint8_t> ((formSize >> 24) & 0xFF);
    v[5] = static_cast<uint8_t> ((formSize >> 16) & 0xFF);
    v[6] = static_cast<uint8_t> ((formSize >> 8) & 0xFF);
    v[7] = static_cast<uint8_t> (formSize & 0xFF);

    return v;
}

std::string tempFilePath (const char* fileName)
{
    const char* dir = std::getenv ("TMPDIR");
    std::string path = (dir != nullptr && dir[0] != '\0') ? dir : "/tmp";

    if (path.back() != '/')
        path.push_back ('/');

    path += fileName;
    return path;
}

//------------------------------------------------------------
// normal group
//------------------------------------------------------------

// The same four file bytes are presented once as 'fl32' and once as
// 'sowt': the compression code alone must change the interpretation.
int handBuiltCodesGiveDifferentInterpretations()
{
    const uint8_t word[4] = {0x3F, 0x80, 0x00, 0x00}; // big-endian float 1.0

    AifcOptions floatOpts;
    floatOpts.bitDepth = 32;
    floatOpts.code = "fl32";
    floatOpts.compressionName = "fl32-handbuilt";
    floatOpts.sound.assign (word, word + 4);

    const std::vector<uint8_t> floatFile = buildAifc (floatOpts);

    AudioFile<float> floatReader;
    floatReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (floatReader.loadFromMemory (floatFile));
    TASK_CHECK (floatReader.getNumChannels() == 1);
    TASK_CHECK (floatReader.getNumSamplesPerChannel() == 1);
    TASK_CHECK (floatReader.getBitDepth() == 32);
    TASK_CHECK (floatReader.getSampleRate() == 48000);
    TASK_CHECK (floatReader.samples[0][0] == 1.0f);

    // the same bit pattern stored little-endian is the integer 0x3F800000
    AifcOptions intOpts;
    intOpts.bitDepth = 32;
    intOpts.code = "sowt";
    intOpts.compressionName = "sowt-handbuilt";
    intOpts.sound = leI32 (0x3F800000);

    const std::vector<uint8_t> intFile = buildAifc (intOpts);

    AudioFile<float> intReader;
    intReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (intReader.loadFromMemory (intFile));
    TASK_CHECK (intReader.getBitDepth() == 32);

    const double expectedIntegerSample = 1065353216.0 / 2147483647.0;
    TASK_CHECK (std::fabs (static_cast<double> (intReader.samples[0][0]) - expectedIntegerSample) < 1e-6);
    TASK_CHECK (intReader.samples[0][0] > 0.49f && intReader.samples[0][0] < 0.50f);

    // the decisive assertion: identical payload bytes, different meaning
    TASK_CHECK (intReader.samples[0][0] != floatReader.samples[0][0]);

    // a hand-built stereo fl32 file: COMM channel and frame counts govern
    // the de-interleaving, and the library write path is never involved
    {
        AifcOptions stereo;
        stereo.channels = 2;
        stereo.frames = 2;
        stereo.bitDepth = 32;
        stereo.code = "fl32";

        const std::vector<uint8_t> values[] = {beF32 (0.5f), beF32 (-0.25f), beF32 (1.5f), beF32 (-1.0f)};

        for (const auto& value : values)
            stereo.sound.insert (stereo.sound.end(), value.begin(), value.end());

        const std::vector<uint8_t> stereoFile = buildAifc (stereo);

        AudioFile<float> stereoReader;
        stereoReader.shouldLogErrorsToConsole (false);
        TASK_CHECK (stereoReader.loadFromMemory (stereoFile));
        TASK_CHECK (stereoReader.getNumChannels() == 2);
        TASK_CHECK (stereoReader.getNumSamplesPerChannel() == 2);
        TASK_CHECK (stereoReader.samples[0][0] == 0.5f);
        TASK_CHECK (stereoReader.samples[1][0] == -0.25f);
        TASK_CHECK (stereoReader.samples[0][1] == 1.5f);
        TASK_CHECK (stereoReader.samples[1][1] == -1.0f);
    }

    return 0;
}

int sowt16ExportBytesAreLittleEndianStereo()
{
    AudioFile<float> source;
    source.shouldLogErrorsToConsole (false);
    source.setAudioBufferSize (2, 2);
    source.setBitDepth (16);
    source.setSampleRate (48000);
    TASK_CHECK (source.setAifcCompression (AifcCompression::Sowt));
    TASK_CHECK (source.getAifcCompression() == AifcCompression::Sowt);

    source.samples[0][0] = 0.5f;
    source.samples[1][0] = -0.25f;
    source.samples[0][1] = 1.0f;
    source.samples[1][1] = -1.0f;

    std::vector<uint8_t> bytes;
    TASK_CHECK (source.saveToMemory (bytes, AudioFileFormat::Aifc));
    TASK_CHECK (std::memcmp (&bytes[0], "FORM", 4) == 0);
    TASK_CHECK (std::memcmp (&bytes[8], "AIFC", 4) == 0);

    // FVER carries the AIFF-C v1 timestamp
    const int fver = findChunk (bytes, "FVER", true);
    TASK_CHECK (fver >= 0);
    TASK_CHECK (be32At (bytes, static_cast<size_t> (fver + 8)) == 0xA2805140u);

    // COMM carries sowt plus a length-checked, padded Pascal name
    const int comm = findChunk (bytes, "COMM", true);
    TASK_CHECK (comm >= 0);
    TASK_CHECK (std::memcmp (&bytes[comm + 26], "sowt", 4) == 0);
    TASK_CHECK (be16At (bytes, static_cast<size_t> (comm + 8)) == 2);
    TASK_CHECK (be32At (bytes, static_cast<size_t> (comm + 10)) == 2);
    TASK_CHECK (be16At (bytes, static_cast<size_t> (comm + 14)) == 16);

    const int nameLength = bytes[static_cast<size_t> (comm + 30)];
    TASK_CHECK (nameLength > 0);
    const int pascalTotal = 1 + nameLength;
    const int paddedTotal = pascalTotal + (pascalTotal & 1);
    TASK_CHECK (be32At (bytes, static_cast<size_t> (comm + 4)) == static_cast<uint32_t> (22 + paddedTotal));

    if (pascalTotal & 1)
        TASK_CHECK (bytes[static_cast<size_t> (comm + 30 + pascalTotal)] == 0);

    // SSND: little-endian interleaved stereo frames
    const int ssnd = findChunk (bytes, "SSND", true);
    TASK_CHECK (ssnd >= 0);
    TASK_CHECK (be32At (bytes, static_cast<size_t> (ssnd + 4)) == static_cast<uint32_t> (8 + 2 * 2 * 2));

    const size_t payload = static_cast<size_t> (ssnd) + 16;

    // frame 0: 0.5 -> 16383 (0x3FFF) LE, -0.25 -> -8191 (0xE001) LE
    TASK_CHECK (bytes[payload + 0] == 0xFF && bytes[payload + 1] == 0x3F);
    TASK_CHECK (bytes[payload + 2] == 0x01 && bytes[payload + 3] == 0xE0);

    // frame 1: 1.0 -> 32767 (0x7FFF) LE, -1.0 -> -32767 (0x8001) LE
    TASK_CHECK (bytes[payload + 4] == 0xFF && bytes[payload + 5] == 0x7F);
    TASK_CHECK (bytes[payload + 6] == 0x01 && bytes[payload + 7] == 0x80);

    AudioFile<float> roundTrip;
    roundTrip.shouldLogErrorsToConsole (false);
    TASK_CHECK (roundTrip.loadFromMemory (bytes));
    TASK_CHECK (roundTrip.getNumChannels() == 2 && roundTrip.getNumSamplesPerChannel() == 2);
    TASK_CHECK (std::fabs (roundTrip.samples[0][0] - 0.5f) < 2e-4f);
    TASK_CHECK (std::fabs (roundTrip.samples[1][0] + 0.25f) < 2e-4f);
    TASK_CHECK (roundTrip.samples[0][1] > 0.999f && roundTrip.samples[1][1] < -0.999f);

    return 0;
}

int fl32ExportIsBigEndianAndKeepsOverFullAmplitude()
{
    AudioFile<float> source;
    source.shouldLogErrorsToConsole (false);
    source.setAudioBufferSize (2, 2);
    source.setBitDepth (32);
    source.setSampleRate (44100);
    TASK_CHECK (source.setAifcCompression (AifcCompression::Fl32));

    source.samples[0][0] = 1.5f;   // finite, over-full
    source.samples[1][0] = -2.0f;  // finite, over-full
    source.samples[0][1] = 0.25f;
    source.samples[1][1] = -0.125f;

    std::vector<uint8_t> bytes;
    TASK_CHECK (source.saveToMemory (bytes, AudioFileFormat::Aifc));

    const int comm = findChunk (bytes, "COMM", true);
    TASK_CHECK (comm >= 0);
    TASK_CHECK (std::memcmp (&bytes[comm + 26], "fl32", 4) == 0);
    TASK_CHECK (be16At (bytes, static_cast<size_t> (comm + 14)) == 32);
    TASK_CHECK (std::memcmp (&bytes[comm + 16], kRate44100, 10) == 0);

    const int ssnd = findChunk (bytes, "SSND", true);
    TASK_CHECK (ssnd >= 0);
    const size_t payload = static_cast<size_t> (ssnd) + 16;

    // big-endian IEEE 754: 1.5 = 3FC00000, -2.0 = C0000000
    const std::vector<uint8_t> expectedFirst = beF32 (1.5f);
    const std::vector<uint8_t> expectedSecond = beF32 (-2.0f);
    TASK_CHECK (std::memcmp (&bytes[payload], expectedFirst.data(), 4) == 0);
    TASK_CHECK (std::memcmp (&bytes[payload + 4], expectedSecond.data(), 4) == 0);
    TASK_CHECK (bytes[payload] == 0x3F && bytes[payload + 3] == 0x00); // definitely big-endian
    TASK_CHECK (bytes[payload + 4] == 0xC0);

    // over-full finite amplitudes survive the round trip unclipped
    AudioFile<float> roundTrip;
    roundTrip.shouldLogErrorsToConsole (false);
    TASK_CHECK (roundTrip.loadFromMemory (bytes));
    TASK_CHECK (roundTrip.samples[0][0] == 1.5f);
    TASK_CHECK (roundTrip.samples[1][0] == -2.0f);
    TASK_CHECK (std::fabs (roundTrip.samples[0][1] - 0.25f) < 1e-7f);
    TASK_CHECK (std::fabs (roundTrip.samples[1][1] + 0.125f) < 1e-7f);

    // a double reader keeps the values too
    AudioFile<double> doubleReader;
    doubleReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (doubleReader.loadFromMemory (bytes));
    TASK_CHECK (doubleReader.samples[0][0] == 1.5);

    // the same buffer exported as sowt-32 is integer encoded (clipped),
    // so the on-disk words must differ from the fl32 words
    AudioFile<float> integerVersion = source;
    TASK_CHECK (integerVersion.setAifcCompression (AifcCompression::Sowt));
    std::vector<uint8_t> integerBytes;
    TASK_CHECK (integerVersion.saveToMemory (integerBytes, AudioFileFormat::Aifc));

    const int integerSsnd = findChunk (integerBytes, "SSND", true);
    TASK_CHECK (integerSsnd >= 0);
    const size_t integerPayload = static_cast<size_t> (integerSsnd) + 16;
    TASK_CHECK (std::memcmp (&integerBytes[integerPayload], &bytes[payload], 4) != 0);
    // 1.5 clips to int32 max 0x7FFFFFFF, stored little-endian
    TASK_CHECK (integerBytes[integerPayload + 0] == 0xFF
             && integerBytes[integerPayload + 1] == 0xFF
             && integerBytes[integerPayload + 2] == 0xFF
             && integerBytes[integerPayload + 3] == 0x7F);

    return 0;
}

int fileAndMemoryEntryPointsProduceIdenticalContent()
{
    AudioFile<float> source;
    source.shouldLogErrorsToConsole (false);
    source.setAudioBufferSize (2, 4);
    source.setBitDepth (16);
    source.setSampleRate (48000);
    TASK_CHECK (source.setAifcCompression (AifcCompression::Sowt));

    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 4; ++i)
            source.samples[c][i] = static_cast<float> ((i - 2 + c) * 0.1);

    std::vector<uint8_t> memoryBytes;
    TASK_CHECK (source.saveToMemory (memoryBytes, AudioFileFormat::Aifc));

    const std::string path = tempFilePath ("aifc_formats_memory_file.aifc");
    TASK_CHECK (source.save (path, AudioFileFormat::Aifc));

    std::ifstream input (path, std::ios::binary);
    TASK_CHECK (input.good());
    std::vector<uint8_t> fileBytes ((std::istreambuf_iterator<char> (input)), std::istreambuf_iterator<char>());
    TASK_CHECK (fileBytes == memoryBytes);

    AudioFile<float> fromFile;
    fromFile.shouldLogErrorsToConsole (false);
    TASK_CHECK (fromFile.load (path));
    AudioFile<float> fromMemory;
    fromMemory.shouldLogErrorsToConsole (false);
    TASK_CHECK (fromMemory.loadFromMemory (memoryBytes));

    TASK_CHECK (fromFile.getNumChannels() == fromMemory.getNumChannels());
    TASK_CHECK (fromFile.getNumSamplesPerChannel() == fromMemory.getNumSamplesPerChannel());
    TASK_CHECK (fromFile.getBitDepth() == fromMemory.getBitDepth());
    TASK_CHECK (fromFile.getSampleRate() == fromMemory.getSampleRate());

    for (int c = 0; c < fromFile.getNumChannels(); ++c)
        for (int i = 0; i < fromFile.getNumSamplesPerChannel(); ++i)
            TASK_CHECK (std::fabs (fromFile.samples[c][i] - fromMemory.samples[c][i]) < 1e-9f);

    std::remove (path.c_str());
    return 0;
}

//------------------------------------------------------------
// boundary group
//------------------------------------------------------------

int sowt24PreservesSignExtension()
{
    AifcOptions opts;
    opts.bitDepth = 24;
    opts.code = "sowt";
    opts.frames = 2;

    // frame 0: -2^23 as little-endian 24-bit, frame 1: 2^23 - 1
    const std::vector<uint8_t> frame0 = leI24 (-8388608);
    const std::vector<uint8_t> frame1 = leI24 (8388607);
    opts.sound.insert (opts.sound.end(), frame0.begin(), frame0.end());
    opts.sound.insert (opts.sound.end(), frame1.begin(), frame1.end());

    const std::vector<uint8_t> file = buildAifc (opts);

    AudioFile<float> reader;
    reader.shouldLogErrorsToConsole (false);
    TASK_CHECK (reader.loadFromMemory (file));
    TASK_CHECK (reader.getNumSamplesPerChannel() == 2);

    // sign extension must make the first sample negative full scale
    TASK_CHECK (reader.samples[0][0] < -1.0f);
    TASK_CHECK (std::fabs (reader.samples[0][0] - (-8388608.0f / 8388607.0f)) < 1e-7f);
    TASK_CHECK (std::fabs (reader.samples[0][1] - 1.0f) < 1e-7f);

    // library round trip at 24 bit
    AudioFile<float> writer;
    writer.shouldLogErrorsToConsole (false);
    writer.setAudioBufferSize (1, 2);
    writer.setBitDepth (24);
    TASK_CHECK (writer.setAifcCompression (AifcCompression::Sowt));
    writer.samples[0][0] = -1.0f;
    writer.samples[0][1] = 1.0f;

    std::vector<uint8_t> bytes;
    TASK_CHECK (writer.saveToMemory (bytes, AudioFileFormat::Aifc));

    const int ssnd = findChunk (bytes, "SSND", true);
    TASK_CHECK (ssnd >= 0);
    const size_t payload = static_cast<size_t> (ssnd) + 16;
    // -1.0 maps to -8388607 (0x800001) with the library's symmetric scaling, LE
    TASK_CHECK (bytes[payload + 0] == 0x01 && bytes[payload + 1] == 0x00 && bytes[payload + 2] == 0x80);
    TASK_CHECK (bytes[payload + 3] == 0xFF && bytes[payload + 4] == 0xFF && bytes[payload + 5] == 0x7F);

    AudioFile<float> roundTrip;
    roundTrip.shouldLogErrorsToConsole (false);
    TASK_CHECK (roundTrip.loadFromMemory (bytes));
    TASK_CHECK (roundTrip.samples[0][0] < -0.99999f && roundTrip.samples[0][1] > 0.99999f);

    return 0;
}

int ssndOffsetExcludedAndOddChunksPadded()
{
    AifcOptions opts;
    opts.bitDepth = 16;
    opts.code = "sowt";
    opts.frames = 2;
    opts.ssndOffset = 4;

    const std::vector<uint8_t> frame0 = leI16 (0x1234);
    const std::vector<uint8_t> frame1 = leI16 (static_cast<int16_t> (0x5678));
    opts.sound.insert (opts.sound.end(), frame0.begin(), frame0.end());
    opts.sound.insert (opts.sound.end(), frame1.begin(), frame1.end());

    // an odd sized annotation chunk forces a pad byte before SSND
    std::vector<uint8_t> annoBody = {'h', 'e', 'l', 'l', 'o'};
    appendChunk (opts.extraChunk, "ANNO", annoBody);

    const std::vector<uint8_t> file = buildAifc (opts);

    const int ssnd = findChunk (file, "SSND", true);
    TASK_CHECK (ssnd >= 0);
    TASK_CHECK (be32At (file, static_cast<size_t> (ssnd + 4)) == 16u); // 8 block fields + 4 offset area + 4 sound
    TASK_CHECK (be32At (file, static_cast<size_t> (ssnd + 8)) == 4u);  // offset field

    AudioFile<float> reader;
    reader.shouldLogErrorsToConsole (false);
    TASK_CHECK (reader.loadFromMemory (file));
    TASK_CHECK (reader.getNumChannels() == 1);
    TASK_CHECK (reader.getNumSamplesPerChannel() == 2);
    TASK_CHECK (std::fabs (reader.samples[0][0] - (0x1234 / 32767.0f)) < 1e-6f);
    TASK_CHECK (std::fabs (reader.samples[0][1] - (static_cast<int16_t> (0x5678) / 32767.0f)) < 1e-6f);

    // an odd sized SSND body (one 24-bit frame) carries a pad byte that the
    // chunk scanner must skip and that must never be counted as sound data
    {
        AifcOptions oddOpts;
        oddOpts.bitDepth = 24;
        oddOpts.code = "sowt";
        oddOpts.frames = 1;
        oddOpts.sound = leI24 (-123456);

        const std::vector<uint8_t> oddFile = buildAifc (oddOpts);

        const int oddSsnd = findChunk (oddFile, "SSND", true);
        TASK_CHECK (oddSsnd >= 0);
        TASK_CHECK (be32At (oddFile, static_cast<size_t> (oddSsnd + 4)) == 11u); // 8 + 3, pad excluded
        TASK_CHECK (oddFile[static_cast<size_t> (oddSsnd) + 8 + 11] == 0);       // pad byte present
        TASK_CHECK (be32At (oddFile, 4) == static_cast<uint32_t> (oddFile.size() - 8));

        AudioFile<float> oddReader;
        oddReader.shouldLogErrorsToConsole (false);
        TASK_CHECK (oddReader.loadFromMemory (oddFile));
        TASK_CHECK (oddReader.getNumChannels() == 1 && oddReader.getNumSamplesPerChannel() == 1);
        TASK_CHECK (std::fabs (oddReader.samples[0][0] - (-123456.0f / 8388607.0f)) < 1e-7f);
    }

    return 0;
}

int invalidAifcFilesAreRejected()
{
    // unknown compression code
    {
        AifcOptions opts;
        opts.code = "NONE";
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // illegal FVER timestamp
    {
        AifcOptions opts;
        opts.version = 0x11223344u;
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // missing FVER chunk
    {
        AifcOptions opts;
        opts.includeVersionChunk = false;
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // fl32 conflicts with a 16-bit bit depth
    {
        AifcOptions opts;
        opts.bitDepth = 16;
        opts.code = "fl32";
        opts.sound = {0x00, 0x00};
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // sowt conflicts with an 8-bit bit depth
    {
        AifcOptions opts;
        opts.bitDepth = 8;
        opts.code = "sowt";
        opts.sound = {0x00};
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // fl32 cannot be kept in an integer sample type
    {
        AifcOptions opts;
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<int16_t> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // Pascal name whose declared length does not fill the COMM chunk
    {
        AifcOptions opts;
        opts.pascalOverride = {10, 'a', 'b', 'c'};
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // Pascal name whose odd-sized body carries a non-zero padding byte
    {
        AifcOptions opts;
        opts.pascalOverride = {2, 'a', 'b', 0x55};
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // COMM advertises more frames than the SSND payload contains
    {
        AifcOptions opts;
        opts.frames = 4;
        opts.sound = {0x3F, 0x80, 0x00, 0x00};
        const std::vector<uint8_t> file = buildAifc (opts);
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
    }

    // explicit output configuration rejects impossible targets
    AudioFile<int16_t> integerFile;
    integerFile.shouldLogErrorsToConsole (false);
    integerFile.setBitDepth (32);
    TASK_CHECK (! integerFile.setAifcCompression (AifcCompression::Fl32));
    TASK_CHECK (integerFile.getAifcCompression() == AifcCompression::Sowt);

    AudioFile<float> shallowFloat;
    shallowFloat.shouldLogErrorsToConsole (false);
    shallowFloat.setBitDepth (16);
    TASK_CHECK (! shallowFloat.setAifcCompression (AifcCompression::Fl32));
    TASK_CHECK (shallowFloat.getAifcCompression() == AifcCompression::Sowt);

    // the refused selection must not leave the object in a broken state
    std::vector<uint8_t> fallbackBytes;
    TASK_CHECK (shallowFloat.saveToMemory (fallbackBytes, AudioFileFormat::Aifc));

    // once fl32 is selected, changing the bit depth afterwards creates an
    // explicit conflict that the writer has to reject
    AudioFile<float> configuredFloat;
    configuredFloat.shouldLogErrorsToConsole (false);
    configuredFloat.setBitDepth (32);
    TASK_CHECK (configuredFloat.setAifcCompression (AifcCompression::Fl32));
    configuredFloat.setBitDepth (16);
    std::vector<uint8_t> rejectedBytes;
    TASK_CHECK (! configuredFloat.saveToMemory (rejectedBytes, AudioFileFormat::Aifc));

    return 0;
}

int oddSizedSoundDataGetsAPadByte()
{
    AudioFile<float> source;
    source.shouldLogErrorsToConsole (false);
    source.setAudioBufferSize (1, 1);
    source.setBitDepth (24);
    TASK_CHECK (source.setAifcCompression (AifcCompression::Sowt));
    source.samples[0][0] = 0.75f;

    std::vector<uint8_t> bytes;
    TASK_CHECK (source.saveToMemory (bytes, AudioFileFormat::Aifc));

    const int ssnd = findChunk (bytes, "SSND", true);
    TASK_CHECK (ssnd >= 0);
    const uint32_t chunkSize = be32At (bytes, static_cast<size_t> (ssnd + 4));
    TASK_CHECK (chunkSize == 11u); // 8 header bytes + 3 sound bytes, pad excluded
    TASK_CHECK (bytes[static_cast<size_t> (ssnd) + 8 + chunkSize] == 0);
    TASK_CHECK (be32At (bytes, 4) == static_cast<uint32_t> (bytes.size() - 8));

    AudioFile<float> roundTrip;
    roundTrip.shouldLogErrorsToConsole (false);
    TASK_CHECK (roundTrip.loadFromMemory (bytes));
    TASK_CHECK (std::fabs (roundTrip.samples[0][0] - 0.75f) < 2e-7f);

    return 0;
}

//------------------------------------------------------------
// compatibility group
//------------------------------------------------------------

int plainAiffKeepsWorking()
{
    AudioFile<double> source;
    source.shouldLogErrorsToConsole (false);
    source.setAudioBufferSize (2, 2);
    source.setBitDepth (16);
    source.setSampleRate (48000);
    source.samples[0][0] = 0.5;
    source.samples[1][0] = -0.25;
    source.samples[0][1] = 1.0;
    source.samples[1][1] = -1.0;

    std::vector<uint8_t> bytes;
    TASK_CHECK (source.saveToMemory (bytes, AudioFileFormat::Aiff));
    TASK_CHECK (std::memcmp (&bytes[0], "FORM", 4) == 0);
    TASK_CHECK (std::memcmp (&bytes[8], "AIFF", 4) == 0);
    TASK_CHECK (findChunk (bytes, "FVER", true) == -1);

    const int comm = findChunk (bytes, "COMM", true);
    TASK_CHECK (comm >= 0);
    TASK_CHECK (be32At (bytes, static_cast<size_t> (comm + 4)) == 18u);

    const int ssnd = findChunk (bytes, "SSND", true);
    TASK_CHECK (ssnd >= 0);
    const size_t payload = static_cast<size_t> (ssnd) + 16;

    // plain AIFF stays big-endian: 0.5 -> 16383 (0x3FFF)
    TASK_CHECK (bytes[payload + 0] == 0x3F && bytes[payload + 1] == 0xFF);
    TASK_CHECK (bytes[payload + 2] == 0xE0 && bytes[payload + 3] == 0x01);

    AudioFile<float> reader;
    reader.shouldLogErrorsToConsole (false);
    TASK_CHECK (reader.loadFromMemory (bytes));
    TASK_CHECK (reader.getNumChannels() == 2 && reader.getNumSamplesPerChannel() == 2);
    TASK_CHECK (std::fabs (reader.samples[0][0] - 0.5f) < 2e-4f);
    TASK_CHECK (reader.samples[0][1] > 0.999f && reader.samples[1][1] < -0.999f);

    // plain AIFF mono 24-bit produces an odd sized SSND body that needs
    // a pad byte; the FORM size must account for it and the save must succeed
    AudioFile<float> odd;
    odd.shouldLogErrorsToConsole (false);
    odd.setAudioBufferSize (1, 1);
    odd.setBitDepth (24);
    odd.setSampleRate (48000);
    odd.samples[0][0] = -0.5f;

    std::vector<uint8_t> oddBytes;
    TASK_CHECK (odd.saveToMemory (oddBytes, AudioFileFormat::Aiff));

    const int oddSsnd = findChunk (oddBytes, "SSND", true);
    TASK_CHECK (oddSsnd >= 0);
    TASK_CHECK (be32At (oddBytes, static_cast<size_t> (oddSsnd) + 4) == 11u); // 8 + 3, pad excluded
    TASK_CHECK (oddBytes[static_cast<size_t> (oddSsnd) + 8 + 11] == 0);
    TASK_CHECK (be32At (oddBytes, 4) == static_cast<uint32_t> (oddBytes.size() - 8));

    AudioFile<float> oddReader;
    oddReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (oddReader.loadFromMemory (oddBytes));
    TASK_CHECK (std::fabs (oddReader.samples[0][0] + 0.5f) < 2e-7f);

    return 0;
}

int waveKeepsWorking()
{
    AudioFile<float> pcm;
    pcm.shouldLogErrorsToConsole (false);
    pcm.setAudioBufferSize (2, 2);
    pcm.setBitDepth (16);
    pcm.setSampleRate (44100);
    pcm.samples[0][0] = 0.5f;
    pcm.samples[1][0] = -0.25f;
    pcm.samples[0][1] = 0.0f;
    pcm.samples[1][1] = -0.75f;

    std::vector<uint8_t> pcmBytes;
    TASK_CHECK (pcm.saveToMemory (pcmBytes, AudioFileFormat::Wave));
    TASK_CHECK (std::memcmp (&pcmBytes[0], "RIFF", 4) == 0);
    TASK_CHECK (std::memcmp (&pcmBytes[8], "WAVE", 4) == 0);

    AudioFile<double> pcmReader;
    pcmReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (pcmReader.loadFromMemory (pcmBytes));
    TASK_CHECK (pcmReader.getNumChannels() == 2 && pcmReader.getBitDepth() == 16);
    TASK_CHECK (std::fabs (pcmReader.samples[0][0] - 0.5) < 2e-4);
    TASK_CHECK (std::fabs (pcmReader.samples[1][1] + 0.75) < 2e-4);

    AudioFile<float> flt;
    flt.shouldLogErrorsToConsole (false);
    flt.setAudioBufferSize (1, 2);
    flt.setBitDepth (32);
    flt.samples[0][0] = 0.75f;
    flt.samples[0][1] = -1.25f;

    std::vector<uint8_t> floatBytes;
    TASK_CHECK (flt.saveToMemory (floatBytes, AudioFileFormat::Wave));

    const int fmt = findChunk (floatBytes, "fmt ", false);
    TASK_CHECK (fmt >= 0);
    TASK_CHECK (floatBytes[static_cast<size_t> (fmt) + 8] == 0x03); // WAVE_FORMAT_IEEE_FLOAT

    AudioFile<float> floatReader;
    floatReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (floatReader.loadFromMemory (floatBytes));
    TASK_CHECK (std::fabs (floatReader.samples[0][0] - 0.75f) < 1e-7f);
    TASK_CHECK (std::fabs (floatReader.samples[0][1] + 1.25f) < 1e-7f);

    // hand-built WAVE with an odd sized chunk before the data chunk:
    // RIFF has no word-alignment pad, so the scanner must skip exactly
    // 8 + chunkSize bytes and still locate 'data'
    {
        std::vector<uint8_t> wav;
        putTag (wav, "RIFF");
        putLe32 (wav, 0); // patched
        putTag (wav, "WAVE");

        std::vector<uint8_t> fmtBody;
        putLe16 (fmtBody, 1);      // PCM
        putLe16 (fmtBody, 1);      // mono
        putLe32 (fmtBody, 8000);   // sample rate
        putLe32 (fmtBody, 16000);  // bytes per second
        putLe16 (fmtBody, 2);      // block align
        putLe16 (fmtBody, 16);     // bit depth
        putTag (wav, "fmt ");
        putLe32 (wav, static_cast<uint32_t> (fmtBody.size()));
        wav.insert (wav.end(), fmtBody.begin(), fmtBody.end());

        const std::vector<uint8_t> oddXml = {'a', 'b', 'c'}; // 3 bytes, no pad
        putTag (wav, "iXML");
        putLe32 (wav, static_cast<uint32_t> (oddXml.size()));
        wav.insert (wav.end(), oddXml.begin(), oddXml.end());

        const uint16_t sampleWord = 0x4000;
        putTag (wav, "data");
        putLe32 (wav, 2);
        putLe16 (wav, sampleWord);

        putLe32 (wav, 0); // scratch before patching RIFF size
        const uint32_t riffSize = static_cast<uint32_t> (wav.size() - 12);
        wav[4] = static_cast<uint8_t> (riffSize & 0xFF);
        wav[5] = static_cast<uint8_t> ((riffSize >> 8) & 0xFF);
        wav[6] = static_cast<uint8_t> ((riffSize >> 16) & 0xFF);
        wav[7] = static_cast<uint8_t> ((riffSize >> 24) & 0xFF);
        wav.resize (wav.size() - 4); // drop scratch bytes

        AudioFile<float> handReader;
        handReader.shouldLogErrorsToConsole (false);
        TASK_CHECK (handReader.loadFromMemory (wav));
        TASK_CHECK (handReader.getNumChannels() == 1 && handReader.getNumSamplesPerChannel() == 1);
        TASK_CHECK (std::fabs (handReader.samples[0][0] - (0x4000 / 32767.0f)) < 1e-6f);
        TASK_CHECK (handReader.iXMLChunk == "abc");
    }

    // library-written WAVE also keeps odd chunks tight, with no pad byte
    {
        AudioFile<float> oddWriter;
        oddWriter.shouldLogErrorsToConsole (false);
        oddWriter.setAudioBufferSize (1, 1);
        oddWriter.setBitDepth (16);
        oddWriter.iXMLChunk = "abc";

        std::vector<uint8_t> oddBytes;
        TASK_CHECK (oddWriter.saveToMemory (oddBytes, AudioFileFormat::Wave));

        const int ixml = findChunk (oddBytes, "iXML", false);
        TASK_CHECK (ixml >= 0);
        TASK_CHECK (le32At (oddBytes, static_cast<size_t> (ixml) + 4) == 3u);
        TASK_CHECK (std::memcmp (&oddBytes[ixml + 8], "abc", 3) == 0);

        // the iXML chunk is written last: the file ends right after the
        // three payload bytes, with no alignment padding
        TASK_CHECK (static_cast<int> (oddBytes.size()) == ixml + 11);
        TASK_CHECK (le32At (oddBytes, 4) == static_cast<uint32_t> (oddBytes.size() - 8));
    }

    return 0;
}

int legacyReadersAndAllSowtDepthsRoundTrip()
{
    // a hand-built fl32 object stays readable through the double type
    {
        AifcOptions opts;
        opts.sound = beF32 (1.25f);
        const std::vector<uint8_t> file = buildAifc (opts);

        AudioFile<double> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (reader.loadFromMemory (file));
        TASK_CHECK (std::fabs (reader.samples[0][0] - 1.25) < 1e-7);
    }

    // sowt at every supported depth round trips, 32-bit included
    const int depths[] = {16, 24, 32};

    for (int depth : depths)
    {
        AudioFile<float> writer;
        writer.shouldLogErrorsToConsole (false);
        writer.setAudioBufferSize (1, 2);
        writer.setBitDepth (depth);
        TASK_CHECK (writer.setAifcCompression (AifcCompression::Sowt));
        writer.samples[0][0] = 0.4f;
        writer.samples[0][1] = -0.6f;

        std::vector<uint8_t> bytes;
        TASK_CHECK (writer.saveToMemory (bytes, AudioFileFormat::Aifc));

        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (reader.loadFromMemory (bytes));
        TASK_CHECK (reader.getBitDepth() == depth);
        TASK_CHECK (std::fabs (reader.samples[0][0] - 0.4f) < 2e-4f);
        TASK_CHECK (std::fabs (reader.samples[0][1] + 0.6f) < 2e-4f);
    }

    return 0;
}

} // namespace

//------------------------------------------------------------
// case registration consumed by task_review/driver.c
//------------------------------------------------------------
const struct task_case task_cases[] =
{
    {"normal",        "handbuilt_codes_differ",        handBuiltCodesGiveDifferentInterpretations},
    {"normal",        "sowt16_export_endianness",      sowt16ExportBytesAreLittleEndianStereo},
    {"normal",        "fl32_export_endianness",        fl32ExportIsBigEndianAndKeepsOverFullAmplitude},
    {"normal",        "file_memory_identical",         fileAndMemoryEntryPointsProduceIdenticalContent},

    {"boundary",      "sowt24_sign_extension",         sowt24PreservesSignExtension},
    {"boundary",      "ssnd_offset_and_padding",       ssndOffsetExcludedAndOddChunksPadded},
    {"boundary",      "invalid_inputs_rejected",       invalidAifcFilesAreRejected},
    {"boundary",      "odd_sound_pad_byte",            oddSizedSoundDataGetsAPadByte},

    {"compatibility", "plain_aiff_keeps_working",      plainAiffKeepsWorking},
    {"compatibility", "wave_keeps_working",            waveKeepsWorking},
    {"compatibility", "legacy_and_all_sowt_depths",    legacyReadersAndAllSowtDepthsRoundTrip}
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]);
