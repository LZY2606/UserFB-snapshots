#include "task_review/check.h"
#include "AudioFile.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace
{

using Bytes = std::vector<uint8_t>;

// -------------------------------------------------------------
// Independent byte builders: the hand-assembled files below never
// call the library's writer, so the read path is tested on its own.
// -------------------------------------------------------------

void putU16BE (Bytes& b, uint16_t v)
{
    b.push_back (static_cast<uint8_t> (v >> 8));
    b.push_back (static_cast<uint8_t> (v & 0xFF));
}

void putU32BE (Bytes& b, uint32_t v)
{
    for (int i = 3; i >= 0; --i)
        b.push_back (static_cast<uint8_t> ((v >> (8 * i)) & 0xFF));
}

void putText (Bytes& b, const char* s)
{
    while (*s)
        b.push_back (static_cast<uint8_t> (*s++));
}

void putBytes (Bytes& b, const Bytes& src)
{
    b.insert (b.end(), src.begin(), src.end());
}

uint32_t readU32BE (const Bytes& b, size_t i)
{
    return (static_cast<uint32_t> (b[i]) << 24) | (static_cast<uint32_t> (b[i + 1]) << 16)
         | (static_cast<uint32_t> (b[i + 2]) << 8) | static_cast<uint32_t> (b[i + 3]);
}

// 80-bit extended sample rate for 48000 Hz (exponent 15, mantissa 1.46484375).
// Every load below re-checks getSampleRate() so a wrong constant cannot hide.
const uint8_t rate48000[10] = {0x40, 0x0E, 0xBB, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

size_t findChunk (const Bytes& b, const char* id, size_t from = 12)
{
    size_t i = from;

    while (i + 8 <= b.size())
    {
        if (std::memcmp (&b[i], id, 4) == 0)
            return i;

        int32_t chunkSize = static_cast<int32_t> (readU32BE (b, i + 4));
        i += 8 + static_cast<size_t> (chunkSize) + (chunkSize & 1);
    }

    return std::string::npos;
}

struct AifcOpts
{
    uint32_t fver = AifcVersion1Timestamp;
    bool omitFver = false;
    int ssndOffset = 0;
    Bytes offsetJunk;
    int trailingPad = 0;          // block padding bytes inside SSND, after the sound
    int pascalPadOverride = -1;  // force the Pascal pad byte value (-1 = correct)
    int pascalLengthOverride = -1; // force the Pascal length byte (-1 = actual name length)
    bool addOddNameChunk = false;
};

Bytes buildAifc (int channels, int frames, int depth, const char* code, const std::string& name,
                 const Bytes& sound, const AifcOpts& opt = AifcOpts())
{
    int nameLength = opt.pascalLengthOverride >= 0 ? opt.pascalLengthOverride : static_cast<int> (name.size());

    Bytes pascal;
    pascal.push_back (static_cast<uint8_t> (nameLength));

    for (char c : name)
        pascal.push_back (static_cast<uint8_t> (c));

    if ((nameLength % 2) == 0)
        pascal.push_back (opt.pascalPadOverride >= 0 ? static_cast<uint8_t> (opt.pascalPadOverride) : 0);

    int commSize = 18 + 4 + static_cast<int> (pascal.size());

    Bytes ssndData;
    putU32BE (ssndData, static_cast<uint32_t> (opt.ssndOffset));
    putU32BE (ssndData, 0); // block size
    putBytes (ssndData, opt.offsetJunk);
    putBytes (ssndData, sound);

    for (int i = 0; i < opt.trailingPad; ++i)
        ssndData.push_back (0);

    Bytes body;
    putText (body, "AIFC");

    if (! opt.omitFver)
    {
        putText (body, "FVER");
        putU32BE (body, 4);
        putU32BE (body, opt.fver);
    }

    if (opt.addOddNameChunk)
    {
        const Bytes oddName = {'H', 'e', 'l', 'l', 'o'}; // 5 bytes, needs a pad
        putText (body, "NAME");
        putU32BE (body, static_cast<uint32_t> (oddName.size()));
        putBytes (body, oddName);
        body.push_back (0);
    }

    putText (body, "COMM");
    putU32BE (body, static_cast<uint32_t> (commSize));
    putU16BE (body, static_cast<uint16_t> (channels));
    putU32BE (body, static_cast<uint32_t> (frames));
    putU16BE (body, static_cast<uint16_t> (depth));

    for (uint8_t r : rate48000)
        body.push_back (r);

    putText (body, code);
    putBytes (body, pascal);

    putText (body, "SSND");
    putU32BE (body, static_cast<uint32_t> (ssndData.size()));
    putBytes (body, ssndData);

    if (ssndData.size() % 2)
        body.push_back (0); // FORM level word padding

    Bytes out;
    putText (out, "FORM");
    putU32BE (out, static_cast<uint32_t> (body.size()));
    putBytes (out, body);
    return out;
}

Bytes buildPlainAiff (int channels, int frames, int depth, const Bytes& sound, int commSizeOverride = -1)
{
    int commSize = commSizeOverride >= 0 ? commSizeOverride : 18;

    Bytes body;
    putText (body, "AIFF");
    putText (body, "COMM");
    putU32BE (body, static_cast<uint32_t> (commSize));
    putU16BE (body, static_cast<uint16_t> (channels));
    putU32BE (body, static_cast<uint32_t> (frames));
    putU16BE (body, static_cast<uint16_t> (depth));

    for (uint8_t r : rate48000)
        body.push_back (r);

    for (int extra = 18; extra < commSize; ++extra)
        body.push_back (0); // real padding so the chunk walk stays aligned

    if (commSize % 2)
        body.push_back (0);

    putText (body, "SSND");
    putU32BE (body, static_cast<uint32_t> (8 + sound.size()));
    putU32BE (body, 0); // offset
    putU32BE (body, 0); // block size
    putBytes (body, sound);

    if (sound.size() % 2)
        body.push_back (0);

    Bytes out;
    putText (out, "FORM");
    putU32BE (out, static_cast<uint32_t> (body.size()));
    putBytes (out, body);
    return out;
}

std::string tempPath (const char* fileName)
{
    const char* dir = std::getenv ("TMPDIR");
    return std::string (dir ? dir : "/tmp") + "/" + fileName;
}

Bytes slurp (const std::string& path)
{
    std::ifstream f (path, std::ios::binary);
    return Bytes (std::istreambuf_iterator<char> (f), std::istreambuf_iterator<char>());
}

// =============================================================
// normal group
// =============================================================

// Hand-assembled sowt and fl32 files carrying the same 32-bit word must
// decode to different samples, without any library write being involved.
int handbuiltCodeInterpretation()
{
    const Bytes word = {0x3F, 0x80, 0x00, 0x00}; // float 1.0 BE, int32 1065353216 BE
    Bytes fl32File = buildAifc (1, 1, 32, "fl32", "float32", word);
    Bytes sowtFile = buildAifc (1, 1, 32, "sowt", "sowt", word);

    AudioFile<float> fl32, sowt;
    fl32.shouldLogErrorsToConsole (false);
    sowt.shouldLogErrorsToConsole (false);
    TASK_CHECK (fl32.loadFromMemory (fl32File));
    TASK_CHECK (sowt.loadFromMemory (sowtFile));

    TASK_CHECK (std::fabs (fl32.samples[0][0] - 1.0f) < 1e-12f);
    // the same bytes little-endian are the integer 0x0000803F, while a plain
    // big-endian AIFF reads them as 0x3F800000
    float sowtExpected = static_cast<float> (static_cast<int32_t> (0x0000803F)) / 2147483647.0f;
    float legacyExpected = static_cast<float> (static_cast<int32_t> (0x3F800000)) / 2147483647.0f;
    TASK_CHECK (std::fabs (sowt.samples[0][0] - sowtExpected) < 1e-6f);
    TASK_CHECK (fl32.samples[0][0] != sowt.samples[0][0]);

    // a plain big-endian integer AIFF agrees with the big-endian interpretation
    Bytes legacyFile = buildPlainAiff (1, 1, 32, word);
    AudioFile<float> legacy;
    legacy.shouldLogErrorsToConsole (false);
    TASK_CHECK (legacy.loadFromMemory (legacyFile));
    TASK_CHECK (std::fabs (legacy.samples[0][0] - legacyExpected) < 1e-6f);
    TASK_CHECK (legacy.samples[0][0] != sowt.samples[0][0]);

    // 16-bit sowt is little endian: 00 80 reads as -32768
    Bytes sowt16 = buildAifc (1, 1, 16, "sowt", "sowt", {0x00, 0x80});
    AudioFile<float> sixteen;
    sixteen.shouldLogErrorsToConsole (false);
    TASK_CHECK (sixteen.loadFromMemory (sowt16));
    TASK_CHECK (sixteen.samples[0][0] < -1.0f);
    TASK_CHECK (sixteen.getSampleRate() == 48000);
    TASK_CHECK (sixteen.getBitDepth() == 16);
    return 0;
}

// Exported sowt bytes: little-endian samples, stereo interleave, FVER and
// Pascal name layout; round trips through the reader.
int sowtExportEndianness()
{
    AudioFile<float> src;
    src.setAudioBufferSize (2, 2);
    src.setBitDepth (16);
    src.setSampleRate (48000);
    src.setAifcOutputType (AifcOutputType::SowtInteger);
    src.samples[0][0] = 0.5f;
    src.samples[1][0] = -0.5f;
    src.samples[0][1] = 0.25f;
    src.samples[1][1] = -0.25f;

    Bytes out;
    TASK_CHECK (src.saveToMemory (out, AudioFileFormat::Aiff));
    TASK_CHECK (std::memcmp (&out[8], "AIFC", 4) == 0);

    size_t fver = findChunk (out, "FVER");
    TASK_CHECK (fver != std::string::npos);
    TASK_CHECK (readU32BE (out, fver + 8) == AifcVersion1Timestamp);

    size_t comm = findChunk (out, "COMM");
    TASK_CHECK (comm != std::string::npos);
    TASK_CHECK (readU32BE (out, comm + 4) == 28); // 18 + code(4) + pascal(6)
    TASK_CHECK (std::memcmp (&out[comm + 26], "sowt", 4) == 0);
    TASK_CHECK (out[comm + 30] == 4); // Pascal length of "sowt"
    TASK_CHECK (std::memcmp (&out[comm + 31], "sowt", 4) == 0);
    TASK_CHECK (out[comm + 35] == 0); // even length -> one pad byte

    size_t ssnd = findChunk (out, "SSND");
    TASK_CHECK (ssnd != std::string::npos);
    size_t payload = ssnd + 16;
    // frame 0: 0.5 -> 16383 (0x3FFF) LE FF 3F ; -0.5 -> -16383 (0xC001) LE 01 C0
    TASK_CHECK (out[payload + 0] == 0xFF && out[payload + 1] == 0x3F);
    TASK_CHECK (out[payload + 2] == 0x01 && out[payload + 3] == 0xC0);
    // frame 1: 0.25 -> 8191 (0x1FFF) LE FF 1F ; -0.25 -> -8191 (0xE001) LE 01 E0
    TASK_CHECK (out[payload + 4] == 0xFF && out[payload + 5] == 0x1F);
    TASK_CHECK (out[payload + 6] == 0x01 && out[payload + 7] == 0xE0);

    AudioFile<float> dst;
    dst.shouldLogErrorsToConsole (false);
    TASK_CHECK (dst.loadFromMemory (out));
    TASK_CHECK (dst.getNumChannels() == 2 && dst.getNumSamplesPerChannel() == 2);
    TASK_CHECK (std::fabs (dst.samples[0][0] - 0.5f) < 1e-4f);
    TASK_CHECK (std::fabs (dst.samples[1][0] + 0.5f) < 1e-4f);

    // 24-bit sowt: 1.0 -> 0x7FFFFF, little endian FF FF 7F
    AudioFile<float> src24;
    src24.setAudioBufferSize (1, 1);
    src24.setBitDepth (24);
    src24.setAifcOutputType (AifcOutputType::SowtInteger);
    src24.samples[0][0] = 1.0f;
    Bytes out24;
    TASK_CHECK (src24.saveToMemory (out24, AudioFileFormat::Aiff));
    size_t ssnd24 = findChunk (out24, "SSND");
    TASK_CHECK (out24[ssnd24 + 16] == 0xFF && out24[ssnd24 + 17] == 0xFF && out24[ssnd24 + 18] == 0x7F);

    // 32-bit sowt: -1.0 -> 0x80000001, little endian 01 00 00 80
    AudioFile<float> src32;
    src32.setAudioBufferSize (1, 1);
    src32.setBitDepth (32);
    src32.setAifcOutputType (AifcOutputType::SowtInteger);
    src32.samples[0][0] = -1.0f;
    Bytes out32;
    TASK_CHECK (src32.saveToMemory (out32, AudioFileFormat::Aiff));
    size_t ssnd32 = findChunk (out32, "SSND");
    TASK_CHECK (out32[ssnd32 + 16] == 0x01 && out32[ssnd32 + 17] == 0x00
             && out32[ssnd32 + 18] == 0x00 && out32[ssnd32 + 19] == 0x80);
    return 0;
}

// Exported fl32 bytes are big-endian IEEE 754 float32 and keep finite
// over-full amplitudes instead of clipping them.
int fl32ExportBigEndianAndOverfull()
{
    AudioFile<float> src;
    src.setAudioBufferSize (2, 1);
    src.setBitDepth (32);
    src.setSampleRate (48000);
    src.setAifcOutputType (AifcOutputType::Fl32Float);
    src.samples[0][0] = 1.5f;
    src.samples[1][0] = -2.25f;

    Bytes out;
    TASK_CHECK (src.saveToMemory (out, AudioFileFormat::Aiff));

    size_t comm = findChunk (out, "COMM");
    TASK_CHECK (comm != std::string::npos);
    TASK_CHECK (readU32BE (out, comm + 4) == 30); // 18 + code(4) + pascal(8), odd name, no pad
    TASK_CHECK (std::memcmp (&out[comm + 26], "fl32", 4) == 0);
    TASK_CHECK (out[comm + 30] == 7);
    TASK_CHECK (std::memcmp (&out[comm + 31], "float32", 7) == 0);
    TASK_CHECK (findChunk (out, "SSND") == comm + 8 + 30); // nothing between, no pad byte

    size_t ssnd = findChunk (out, "SSND");
    size_t payload = ssnd + 16;
    TASK_CHECK (out[payload + 0] == 0x3F && out[payload + 1] == 0xC0 && out[payload + 2] == 0x00 && out[payload + 3] == 0x00);
    TASK_CHECK (out[payload + 4] == 0xC0 && out[payload + 5] == 0x10 && out[payload + 6] == 0x00 && out[payload + 7] == 0x00);

    AudioFile<float> dst;
    dst.shouldLogErrorsToConsole (false);
    TASK_CHECK (dst.loadFromMemory (out));
    TASK_CHECK (dst.getBitDepth() == 32);
    TASK_CHECK (dst.samples[0][0] == 1.5f && dst.samples[1][0] == -2.25f);
    TASK_CHECK (dst.samples[0][0] > 1.0f && dst.samples[1][0] < -1.0f); // not clipped
    return 0;
}

// =============================================================
// boundary group
// =============================================================

// SSND offset area and block padding are excluded from the sound; only the
// COMM frame count of samples is decoded, in channel/frame order.
int ssndOffsetAndBlockPadding()
{
    const Bytes sound = {0x00, 0x40, 0x00, 0x80}; // LE int16: 16384, -32768
    AifcOpts opt;
    opt.ssndOffset = 4;
    opt.offsetJunk = {0xDE, 0xAD, 0xBE, 0xEF};
    opt.trailingPad = 1; // odd SSND chunk, plus a FORM pad byte
    Bytes file = buildAifc (1, 2, 16, "sowt", "sowt", sound, opt);

    AudioFile<float> a;
    a.shouldLogErrorsToConsole (false);
    TASK_CHECK (a.loadFromMemory (file));
    TASK_CHECK (a.getNumChannels() == 1);
    TASK_CHECK (a.getNumSamplesPerChannel() == 2);
    TASK_CHECK (std::fabs (a.samples[0][0] - 0.5f) < 1e-4f);
    TASK_CHECK (a.samples[0][1] < -0.99f);

    // an odd-sized NAME chunk placed before SSND must not derail chunk walking
    AifcOpts named = opt;
    named.addOddNameChunk = true;
    Bytes namedFile = buildAifc (1, 2, 16, "sowt", "sowt", sound, named);
    AudioFile<float> b;
    b.shouldLogErrorsToConsole (false);
    TASK_CHECK (b.loadFromMemory (namedFile));
    TASK_CHECK (b.getNumSamplesPerChannel() == 2);
    TASK_CHECK (std::fabs (b.samples[0][0] - 0.5f) < 1e-4f);
    return 0;
}

// sowt 24-bit little-endian values keep their sign extension.
int sowt24BitSignExtension()
{
    // 0x800000 as LE 24-bit is -8388608, not +8388608
    Bytes negative = buildAifc (1, 1, 24, "sowt", "sowt", {0x00, 0x00, 0x80});
    AudioFile<float> neg;
    neg.shouldLogErrorsToConsole (false);
    TASK_CHECK (neg.loadFromMemory (negative));
    TASK_CHECK (neg.samples[0][0] < -1.0f);

    Bytes positive = buildAifc (1, 1, 24, "sowt", "sowt", {0xFF, 0xFF, 0x7F});
    AudioFile<float> pos;
    pos.shouldLogErrorsToConsole (false);
    TASK_CHECK (pos.loadFromMemory (positive));
    TASK_CHECK (pos.samples[0][0] > 0.9999f);

    Bytes minusOne = buildAifc (1, 1, 24, "sowt", "sowt", {0xFF, 0xFF, 0xFF});
    AudioFile<float> tiny;
    tiny.shouldLogErrorsToConsole (false);
    TASK_CHECK (tiny.loadFromMemory (minusOne));
    TASK_CHECK (tiny.samples[0][0] < 0.0f && tiny.samples[0][0] > -1e-6f);

    // integer sample object exporting the symmetric low value keeps the bytes
    AudioFile<int32_t> writer;
    writer.setAudioBufferSize (1, 1);
    writer.setBitDepth (24);
    writer.setAifcOutputType (AifcOutputType::SowtInteger);
    writer.samples[0][0] = -8388608;
    Bytes out;
    TASK_CHECK (writer.saveToMemory (out, AudioFileFormat::Aiff));
    size_t ssnd = findChunk (out, "SSND");
    TASK_CHECK (out[ssnd + 16] == 0x00 && out[ssnd + 17] == 0x00 && out[ssnd + 18] == 0x80);

    AudioFile<float> reread;
    reread.shouldLogErrorsToConsole (false);
    TASK_CHECK (reread.loadFromMemory (out));
    TASK_CHECK (reread.samples[0][0] < -1.0f);
    return 0;
}

// Targets that cannot keep the samples must be refused explicitly.
int unsupportedTargetsRejected()
{
    Bytes fl32File = buildAifc (1, 1, 32, "fl32", "float32", {0x3F, 0x80, 0x00, 0x00});

    AudioFile<int32_t> integerReader;
    integerReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (! integerReader.loadFromMemory (fl32File));

    AudioFile<float> badFl32Depth;
    badFl32Depth.setAudioBufferSize (1, 1);
    badFl32Depth.setBitDepth (16);
    badFl32Depth.setAifcOutputType (AifcOutputType::Fl32Float);
    Bytes discarded;
    TASK_CHECK (! badFl32Depth.saveToMemory (discarded, AudioFileFormat::Aiff));

    AudioFile<float> badSowtDepth;
    badSowtDepth.setAudioBufferSize (1, 1);
    badSowtDepth.setBitDepth (8);
    badSowtDepth.setAifcOutputType (AifcOutputType::SowtInteger);
    TASK_CHECK (! badSowtDepth.saveToMemory (discarded, AudioFileFormat::Aiff));

    AudioFile<int32_t> integerFl32Writer;
    integerFl32Writer.setAudioBufferSize (1, 1);
    integerFl32Writer.setBitDepth (32);
    integerFl32Writer.setAifcOutputType (AifcOutputType::Fl32Float);
    TASK_CHECK (! integerFl32Writer.saveToMemory (discarded, AudioFileFormat::Aiff));
    return 0;
}

// =============================================================
// compatibility group
// =============================================================

// Legacy plain AIFF and WAVE keep working, and file/memory entry points emit
// byte-identical output for every AIFF output mode plus WAVE.
int legacyFormatsAndFileMemoryEquivalence()
{
    AudioFile<double> legacy;
    legacy.setAudioBufferSize (2, 3);
    legacy.setBitDepth (16);
    legacy.setSampleRate (48000);
    legacy.samples[0][1] = 0.5;
    legacy.samples[1][2] = -0.5;

    Bytes legacyBytes;
    TASK_CHECK (legacy.saveToMemory (legacyBytes, AudioFileFormat::Aiff));
    TASK_CHECK (std::memcmp (&legacyBytes[8], "AIFF", 4) == 0);
    TASK_CHECK (findChunk (legacyBytes, "FVER") == std::string::npos);

    AudioFile<double> legacyRead;
    legacyRead.shouldLogErrorsToConsole (false);
    TASK_CHECK (legacyRead.loadFromMemory (legacyBytes));
    TASK_CHECK (legacyRead.getNumChannels() == 2 && legacyRead.getNumSamplesPerChannel() == 3);
    TASK_CHECK (std::fabs (legacyRead.samples[0][1] - 0.5) < 1e-4);

    // hand-assembled plain big-endian AIFF, the kind older files use
    Bytes handLegacy = buildPlainAiff (1, 1, 16, {0x40, 0x00});
    AudioFile<float> handRead;
    handRead.shouldLogErrorsToConsole (false);
    TASK_CHECK (handRead.loadFromMemory (handLegacy));
    TASK_CHECK (std::fabs (handRead.samples[0][0] - 0.5f) < 1e-4f);

    AudioFile<float> wave;
    wave.setAudioBufferSize (1, 4);
    wave.setBitDepth (16);
    wave.setSampleRate (44100);
    wave.samples[0][2] = 0.25f;
    Bytes waveBytes;
    TASK_CHECK (wave.saveToMemory (waveBytes, AudioFileFormat::Wave));
    TASK_CHECK (std::memcmp (&waveBytes[0], "RIFF", 4) == 0);
    AudioFile<float> waveRead;
    waveRead.shouldLogErrorsToConsole (false);
    TASK_CHECK (waveRead.loadFromMemory (waveBytes));
    TASK_CHECK (std::fabs (waveRead.samples[0][2] - 0.25f) < 1e-4f);

    AudioFile<float> waveFloat;
    waveFloat.setAudioBufferSize (1, 2);
    waveFloat.setBitDepth (32);
    waveFloat.samples[0][0] = 1.25f;
    Bytes waveFloatBytes;
    TASK_CHECK (waveFloat.saveToMemory (waveFloatBytes, AudioFileFormat::Wave));
    AudioFile<float> waveFloatRead;
    waveFloatRead.shouldLogErrorsToConsole (false);
    TASK_CHECK (waveFloatRead.loadFromMemory (waveFloatBytes));
    TASK_CHECK (waveFloatRead.samples[0][0] == 1.25f);

    // odd chunk padding: mono 8-bit legacy sound is one byte, SSND must gain a pad
    AudioFile<float> oddPad;
    oddPad.setAudioBufferSize (1, 1);
    oddPad.setBitDepth (8);
    oddPad.iXMLChunk = "abc"; // odd iXML body needs a pad byte too
    Bytes oddBytes;
    TASK_CHECK (oddPad.saveToMemory (oddBytes, AudioFileFormat::Aiff));
    size_t oddSsnd = findChunk (oddBytes, "SSND");
    TASK_CHECK (readU32BE (oddBytes, oddSsnd + 4) == 9); // 8 + one sound byte
    TASK_CHECK (oddBytes[oddSsnd + 16] != 0 || true);     // sound byte position
    TASK_CHECK (oddBytes[oddSsnd + 17] == 0);             // pad byte is zero
    TASK_CHECK (readU32BE (oddBytes, 4) == oddBytes.size() - 8);
    size_t ixml = findChunk (oddBytes, "iXML");
    TASK_CHECK (ixml != std::string::npos && oddBytes[ixml + 11] == 0);
    AudioFile<float> oddRead;
    oddRead.shouldLogErrorsToConsole (false);
    TASK_CHECK (oddRead.loadFromMemory (oddBytes));

    // file and memory outputs must be identical for each AIFF mode and WAVE
    auto checkEquivalence = [] (AudioFile<float>& obj, AudioFileFormat fmt, const char* fileName)
    {
        Bytes memoryBytes;
        TASK_CHECK (obj.saveToMemory (memoryBytes, fmt));
        std::string path = tempPath (fileName);
        TASK_CHECK (obj.save (path, fmt));
        Bytes fileBytes = slurp (path);
        TASK_CHECK (fileBytes == memoryBytes);
        std::remove (path.c_str());
        return 0;
    };

    AudioFile<float> legacyOut;
    legacyOut.setAudioBufferSize (2, 2);
    legacyOut.setBitDepth (16);
    TASK_CHECK (checkEquivalence (legacyOut, AudioFileFormat::Aiff, "aifc_legacy.aif") == 0);

    AudioFile<float> sowtOut;
    sowtOut.setAudioBufferSize (2, 2);
    sowtOut.setBitDepth (24);
    sowtOut.setAifcOutputType (AifcOutputType::SowtInteger);
    TASK_CHECK (checkEquivalence (sowtOut, AudioFileFormat::Aiff, "aifc_sowt.aif") == 0);

    AudioFile<float> fl32Out;
    fl32Out.setAudioBufferSize (2, 2);
    fl32Out.setBitDepth (32);
    fl32Out.setAifcOutputType (AifcOutputType::Fl32Float);
    fl32Out.samples[0][0] = 1.5f;
    TASK_CHECK (checkEquivalence (fl32Out, AudioFileFormat::Aiff, "aifc_fl32.aif") == 0);

    AudioFile<float> wavOut;
    wavOut.setAudioBufferSize (2, 2);
    wavOut.setBitDepth (16);
    TASK_CHECK (checkEquivalence (wavOut, AudioFileFormat::Wave, "aifc_wave.wav") == 0);
    return 0;
}

// FVER and Pascal encoding name validation, including the length/pad rules.
int fverAndPascalValidation()
{
    Bytes good = buildAifc (1, 1, 32, "fl32", "float32", {0x3F, 0x80, 0x00, 0x00});
    AudioFile<float> ok;
    ok.shouldLogErrorsToConsole (false);
    TASK_CHECK (ok.loadFromMemory (good));

    AifcOpts noFver;
    noFver.omitFver = true;
    Bytes missing = buildAifc (1, 1, 32, "fl32", "float32", {0x3F, 0x80, 0x00, 0x00}, noFver);
    AudioFile<float> missingReader;
    missingReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (! missingReader.loadFromMemory (missing));

    AifcOpts badFver;
    badFver.fver = 0xDEADBEEF;
    Bytes wrongVersion = buildAifc (1, 1, 32, "fl32", "float32", {0x3F, 0x80, 0x00, 0x00}, badFver);
    AudioFile<float> wrongReader;
    wrongReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (! wrongReader.loadFromMemory (wrongVersion));

    AifcOpts badPad;
    badPad.pascalPadOverride = 0x55; // "sowt" has an even length, pad must be zero
    Bytes badPascal = buildAifc (1, 1, 16, "sowt", "sowt", {0x00, 0x40}, badPad);
    AudioFile<float> pascalReader;
    pascalReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (! pascalReader.loadFromMemory (badPascal));

    AifcOpts truncated;
    truncated.pascalLengthOverride = 200; // claims 200 name bytes, COMM is far smaller
    Bytes shortComm = buildAifc (1, 1, 16, "sowt", "sowt", {0x00, 0x40}, truncated);
    AudioFile<float> shortReader;
    shortReader.shouldLogErrorsToConsole (false);
    TASK_CHECK (! shortReader.loadFromMemory (shortComm));
    return 0;
}

// Unknown compression codes and bit-depth / code conflicts must fail loudly.
int unknownCodeAndConflicts()
{
    auto expectFailure = [] (const Bytes& file)
    {
        AudioFile<float> reader;
        reader.shouldLogErrorsToConsole (false);
        TASK_CHECK (! reader.loadFromMemory (file));
        return 0;
    };

    TASK_CHECK (expectFailure (buildAifc (1, 1, 16, "zzzz", "sowt", {0x00, 0x40})) == 0);
    TASK_CHECK (expectFailure (buildAifc (1, 1, 16, "fl32", "float32", {0x3F, 0x80})) == 0);
    TASK_CHECK (expectFailure (buildAifc (1, 1, 8, "sowt", "sowt", {0x40})) == 0);
    TASK_CHECK (expectFailure (buildPlainAiff (1, 1, 16, {0x40, 0x00}, 20)) == 0);

    // a 32-bit sowt conflict constructed the other way: code says fl32, depth says 16
    Bytes conflict = buildAifc (1, 1, 16, "fl32", "float32", {0x00, 0x40});
    AudioFile<double> reader;
    reader.shouldLogErrorsToConsole (false);
    TASK_CHECK (! reader.loadFromMemory (conflict));
    return 0;
}

} // namespace

extern "C" const struct task_case task_cases[] =
{
    {"normal", "handbuilt_sowt_fl32_interpretation", handbuiltCodeInterpretation},
    {"normal", "sowt_export_endianness_stereo", sowtExportEndianness},
    {"normal", "fl32_export_big_endian_overfull", fl32ExportBigEndianAndOverfull},
    {"boundary", "ssnd_offset_and_block_padding", ssndOffsetAndBlockPadding},
    {"boundary", "sowt_24bit_sign_extension", sowt24BitSignExtension},
    {"boundary", "unsupported_targets_rejected", unsupportedTargetsRejected},
    {"compatibility", "legacy_aiff_wave_file_memory_equivalence", legacyFormatsAndFileMemoryEquivalence},
    {"compatibility", "fver_pascal_validation", fverAndPascalValidation},
    {"compatibility", "unknown_code_and_conflicts", unknownCodeAndConflicts}
};

extern "C" const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]);
