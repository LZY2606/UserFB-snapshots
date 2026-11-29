/*
	AIFF in-place splice target tests.

	The AIFF files used here are assembled and traversed with local
	byte-level code rather than through the library, so the on-disk
	layout (chunk order, padding, SSND offset area, unknown chunks)
	is verified independently.  The library is used only to open the
	resulting files and to read audio through its public API.
*/

#include <audiofile.h>
#include "afinternal.h"
#include "task_support/check.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>
#include <fcntl.h>

namespace
{

typedef std::vector<uint8_t> Bytes;

void put8(Bytes &b, uint8_t v) { b.push_back(v); }

void put16(Bytes &b, uint16_t v)
{
	b.push_back(static_cast<uint8_t>(v >> 8));
	b.push_back(static_cast<uint8_t>(v));
}

void put32(Bytes &b, uint32_t v)
{
	b.push_back(static_cast<uint8_t>(v >> 24));
	b.push_back(static_cast<uint8_t>(v >> 16));
	b.push_back(static_cast<uint8_t>(v >> 8));
	b.push_back(static_cast<uint8_t>(v));
}

void putBytes(Bytes &b, const void *data, size_t n)
{
	const uint8_t *p = static_cast<const uint8_t *>(data);
	b.insert(b.end(), p, p + n);
}

uint16_t get16(const Bytes &b, size_t off)
{
	return static_cast<uint16_t>((b[off] << 8) | b[off + 1]);
}

uint32_t get32(const Bytes &b, size_t off)
{
	return (static_cast<uint32_t>(b[off]) << 24) |
		(static_cast<uint32_t>(b[off + 1]) << 16) |
		(static_cast<uint32_t>(b[off + 2]) << 8) |
		static_cast<uint32_t>(b[off + 3]);
}

Bytes chunk(const char id[4], const Bytes &payload)
{
	Bytes c;
	putBytes(c, id, 4);
	put32(c, static_cast<uint32_t>(payload.size()));
	putBytes(c, payload.data(), payload.size());
	if (payload.size() & 1)
		put8(c, 0);
	return c;
}

/* 80-bit extended encoding of 44100 Hz. */
const uint8_t kRate44100[10] =
{ 0x40, 0x0E, 0xAC, 0x44, 0, 0, 0, 0, 0, 0 };

Bytes commChunk(uint16_t channels, uint32_t frames, uint16_t width)
{
	Bytes p;
	put16(p, channels);
	put32(p, frames);
	put16(p, width);
	putBytes(p, kRate44100, 10);
	return chunk("COMM", p);
}

Bytes ssndChunk(uint32_t offset, uint32_t blockSize,
	const Bytes &offsetArea, const Bytes &pcm)
{
	Bytes p;
	put32(p, offset);
	put32(p, blockSize);
	putBytes(p, offsetArea.data(), offsetArea.size());
	putBytes(p, pcm.data(), pcm.size());
	return chunk("SSND", p);
}

struct MarkerSpec
{
	uint16_t id;
	uint32_t position;
	const char *name;
};

Bytes markChunk(const std::vector<MarkerSpec> &markers)
{
	Bytes p;
	put16(p, static_cast<uint16_t>(markers.size()));
	for (size_t i = 0; i < markers.size(); i++)
	{
		put16(p, markers[i].id);
		put32(p, markers[i].position);
		uint8_t nameLength = static_cast<uint8_t>(
			std::strlen(markers[i].name));
		put8(p, nameLength);
		putBytes(p, markers[i].name, nameLength);
		if ((nameLength % 2) == 0)
			put8(p, 0);
	}
	return chunk("MARK", p);
}

struct InstSpec
{
	uint16_t sustainMode, sustainBegin, sustainEnd;
	uint16_t releaseMode, releaseBegin, releaseEnd;
};

Bytes instChunk(const InstSpec &inst)
{
	Bytes p;
	put8(p, 60);		/* base note */
	put8(p, 0);		/* detune */
	put8(p, 0);		/* low note */
	put8(p, 127);	/* high note */
	put8(p, 1);		/* low velocity */
	put8(p, 127);	/* high velocity */
	put16(p, 0);	/* gain */
	put16(p, inst.sustainMode);
	put16(p, inst.sustainBegin);
	put16(p, inst.sustainEnd);
	put16(p, inst.releaseMode);
	put16(p, inst.releaseBegin);
	put16(p, inst.releaseEnd);
	return chunk("INST", p);
}

Bytes formAiff(const std::vector<Bytes> &chunks)
{
	Bytes body;
	putBytes(body, "AIFF", 4);
	for (size_t i = 0; i < chunks.size(); i++)
		putBytes(body, chunks[i].data(), chunks[i].size());

	Bytes file;
	putBytes(file, "FORM", 4);
	put32(file, static_cast<uint32_t>(body.size()));
	putBytes(file, body.data(), body.size());
	return file;
}

struct ChunkView
{
	char id[5];
	uint32_t size;
	size_t header;
	size_t data;
	bool padded;
};

struct AiffView
{
	uint32_t formSize;
	std::vector<ChunkView> chunks;
};

AiffView parseAiff(const Bytes &file)
{
	AiffView view;
	view.formSize = get32(file, 4);
	size_t pos = 12;
	size_t end = 8 + view.formSize;
	while (pos + 8 <= end)
	{
		ChunkView c;
		std::memcpy(c.id, &file[pos], 4);
		c.id[4] = '\0';
		c.size = get32(file, pos + 4);
		c.header = pos;
		c.data = pos + 8;
		c.padded = (c.size & 1) != 0;
		view.chunks.push_back(c);
		pos += 8 + c.size + (c.padded ? 1 : 0);
	}
	return view;
}

const ChunkView *findChunk(const AiffView &view, const char *id)
{
	for (size_t i = 0; i < view.chunks.size(); i++)
		if (std::strcmp(view.chunks[i].id, id) == 0)
			return &view.chunks[i];
	return NULL;
}

Bytes chunkBytes(const Bytes &file, const ChunkView &c)
{
	return Bytes(file.begin() + c.header,
		file.begin() + c.header + 8 + c.size + (c.padded ? 1 : 0));
}

std::string makeTempPath()
{
	const char *dir = std::getenv("TMPDIR");
	std::string templ = (dir && *dir) ? std::string(dir) : std::string("/tmp");
	templ += "/aiff-splice-XXXXXX";
	std::vector<char> buffer(templ.begin(), templ.end());
	buffer.push_back('\0');
	int fd = mkstemp(buffer.data());
	if (fd < 0)
		return std::string();
	close(fd);
	return std::string(buffer.data());
}

void writeFile(const std::string &path, const Bytes &data)
{
	FILE *f = std::fopen(path.c_str(), "wb");
	std::fwrite(data.data(), 1, data.size(), f);
	std::fclose(f);
}

Bytes readFile(const std::string &path)
{
	Bytes data;
	FILE *f = std::fopen(path.c_str(), "rb");
	uint8_t buffer[4096];
	size_t n;
	while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0)
		data.insert(data.end(), buffer, buffer + n);
	std::fclose(f);
	return data;
}

Bytes be16Samples(const std::vector<int16_t> &samples)
{
	Bytes b;
	for (size_t i = 0; i < samples.size(); i++)
		put16(b, static_cast<uint16_t>(samples[i]));
	return b;
}

Bytes be24Samples(const std::vector<int32_t> &samples)
{
	Bytes b;
	for (size_t i = 0; i < samples.size(); i++)
	{
		uint32_t v = static_cast<uint32_t>(samples[i]);
		b.push_back(static_cast<uint8_t>(v >> 16));
		b.push_back(static_cast<uint8_t>(v >> 8));
		b.push_back(static_cast<uint8_t>(v));
	}
	return b;
}

/* ------------------------------------------------------------------ */
/* layout group                                                        */
/* ------------------------------------------------------------------ */

int layoutOddPayload()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	/*
		24-bit mono, one frame: the three-byte SSND payload makes the
		chunk odd-sized so it carries a pad byte.  A non-zero SSND
		offset with recognizable offset-area bytes is used, and
		unknown chunks bracket the SSND chunk.
	*/
	Bytes pcm = be24Samples(std::vector<int32_t>(1, 0x123456));
	Bytes offsetArea;
	put32(offsetArea, 0xA55AA55A);
	Bytes unknownBefore = chunk("zzB4", Bytes{1, 2, 3, 4, 5});
	Bytes unknownAfter = chunk("zzAf", Bytes{9, 8, 7, 6, 5, 4, 3});
	Bytes markers = markChunk({
		{ 1, 0, "zero" }, { 2, 1, "end" }
	});

	Bytes file = formAiff({
		unknownBefore,
		commChunk(1, 1, 24),
		markers,
		ssndChunk(4, 512, offsetArea, pcm),
		unknownAfter
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h != AF_NULL_FILEHANDLE);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 1);

	/* Grow: insert one frame at the tail, the SSND pad disappears. */
	Bytes inserted = be24Samples(std::vector<int32_t>(1, 0x789ABC));
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 1, 0,
		inserted.data(), 1) == AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 2);

	Bytes grown = readFile(path);
	AiffView grownView = parseAiff(grown);
	TASK_CHECK(grownView.formSize == grown.size() - 8);
	const ChunkView *grownSsnd = findChunk(grownView, "SSND");
	TASK_CHECK(grownSsnd != NULL);
	TASK_CHECK(grownSsnd->size == 8 + 4 + 6);
	TASK_CHECK(grownSsnd->padded == false);
	TASK_CHECK(get32(grown, grownSsnd->data) == 4);
	TASK_CHECK(get32(grown, grownSsnd->data + 4) == 512);
	/* The offset area bytes are untouched. */
	TASK_CHECK(get32(grown, grownSsnd->data + 8) == 0xA55AA55A);
	/* The inserted native big-endian bytes land at the tail. */
	TASK_CHECK(grown[grownSsnd->data + 12 + 3] == 0x78 &&
		grown[grownSsnd->data + 12 + 4] == 0x9A &&
		grown[grownSsnd->data + 12 + 5] == 0xBC);

	/* Shrink back: the pad byte returns and the file shrinks. */
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 1, 1, NULL, 0) ==
		AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 1);
	TASK_CHECK(afCloseFile(h) == 0);

	Bytes shrunk = readFile(path);
	TASK_CHECK(shrunk == file);
	AiffView shrunkView = parseAiff(shrunk);
	const ChunkView *shrunkSsnd = findChunk(shrunkView, "SSND");
	TASK_CHECK(shrunkSsnd->padded == true);
	TASK_CHECK(shrunkView.chunks.size() == grownView.chunks.size());
	TASK_CHECK(std::strcmp(shrunkView.chunks[0].id, "zzB4") == 0);
	TASK_CHECK(std::strcmp(shrunkView.chunks.back().id, "zzAf") == 0);
	TASK_CHECK(chunkBytes(shrunk, shrunkView.chunks[0]) == unknownBefore);
	TASK_CHECK(chunkBytes(shrunk, shrunkView.chunks.back()) == unknownAfter);

	unlink(path.c_str());
	return 0;
}

int layoutRepeatedEdits()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	Bytes pcm = be16Samples({10, 20, 30, 40, 50, 60});
	Bytes before = chunk("free", Bytes{0xDE, 0xAD});
	Bytes after = chunk("zzZ9", Bytes{1, 1, 2, 3, 5, 8, 13});
	Bytes markers = markChunk({
		{ 7, 2, "a" }, { 8, 4, "b" }, { 9, 6, "tail" }
	});
	Bytes file = formAiff({
		before, commChunk(1, 6, 16), markers,
		ssndChunk(0, 0, Bytes(), pcm), after
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);

	/* Insert two frames at position 2. */
	Bytes ins1 = be16Samples({21, 22});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 2, 0,
		ins1.data(), 2) == AF_SUCCEED);
	/* Delete the three frames that now span positions 4..6. */
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 4, 3, NULL, 0) ==
		AF_SUCCEED);
	/* Insert one frame at the new tail. */
	Bytes ins2 = be16Samples({99});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 5, 0,
		ins2.data(), 1) == AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 6);
	TASK_CHECK(afCloseFile(h) == 0);

	Bytes result = readFile(path);
	AiffView view = parseAiff(result);
	TASK_CHECK(view.formSize == result.size() - 8);

	/* Chunk count, identities and relative order are preserved. */
	TASK_CHECK(view.chunks.size() == 5);
	TASK_CHECK(std::strcmp(view.chunks[0].id, "free") == 0);
	TASK_CHECK(std::strcmp(view.chunks[1].id, "COMM") == 0);
	TASK_CHECK(std::strcmp(view.chunks[2].id, "MARK") == 0);
	TASK_CHECK(std::strcmp(view.chunks[3].id, "SSND") == 0);
	TASK_CHECK(std::strcmp(view.chunks[4].id, "zzZ9") == 0);
	TASK_CHECK(chunkBytes(result, view.chunks[0]) == before);
	TASK_CHECK(chunkBytes(result, view.chunks[4]) == after);

	const ChunkView *comm = findChunk(view, "COMM");
	TASK_CHECK(get32(result, comm->data + 2) == 6);
	const ChunkView *ssnd = findChunk(view, "SSND");
	TASK_CHECK(ssnd->size == 8 + 12);

	/* Independently decode the final PCM. */
	static const int16_t expected[] =
		{ 10, 20, 21, 22, 60, 99 };
	for (size_t i = 0; i < 6; i++)
		TASK_CHECK(static_cast<int16_t>(
			get16(result, ssnd->data + 8 + 2 * i)) == expected[i]);

	unlink(path.c_str());
	return 0;
}

int layoutEmptyFile()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	Bytes file = formAiff({
		commChunk(2, 0, 16),
		ssndChunk(0, 0, Bytes(), Bytes())
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 0);

	/* Tail insertion into an empty file: start may equal the tail. */
	Bytes inserted = be16Samples({1, 2, 3, 4});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, 0,
		inserted.data(), 2) == AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 2);

	/* Deleting every frame is allowed. */
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, 2, NULL, 0) ==
		AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 0);
	TASK_CHECK(afCloseFile(h) == 0);

	Bytes result = readFile(path);
	AiffView view = parseAiff(result);
	TASK_CHECK(view.formSize == result.size() - 8);
	const ChunkView *ssnd = findChunk(view, "SSND");
	TASK_CHECK(ssnd->size == 8);
	const ChunkView *comm = findChunk(view, "COMM");
	TASK_CHECK(get32(result, comm->data + 2) == 0);

	unlink(path.c_str());
	return 0;
}

int layoutChunksAfterSsnd()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	/*
		Unusual but legal ordering: SSND comes first, followed by
		COMM, MARK and INST, then an unknown trailing chunk.  All the
		metadata chunk positions must move together with the audio.
	*/
	Bytes markers = markChunk({
		{ 1, 0, "head" }, { 2, 3, "loop-end" }
	});
	InstSpec inst = {
		AF_LOOP_MODE_FORW, 1, 2,		/* sustain loop stays valid */
		0, 0, 0						/* release loop off */
	};
	Bytes pcm = be16Samples({11, 22, 33, 44});
	Bytes trailing = chunk("zzT0", Bytes{7, 7, 7});
	Bytes file = formAiff({
		ssndChunk(0, 0, Bytes(), pcm),
		commChunk(1, 4, 16),
		markers,
		instChunk(inst),
		trailing
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 4);

	/* Insert two frames at the head. */
	Bytes inserted = be16Samples({55, 66});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, 0,
		inserted.data(), 2) == AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 6);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 1) == 2);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 2) == 5);
	TASK_CHECK(afGetLoopMode(h, AF_DEFAULT_INST, 1) ==
		AF_LOOP_MODE_FORW);

	Bytes grown = readFile(path);
	AiffView grownView = parseAiff(grown);
	TASK_CHECK(grownView.formSize == grown.size() - 8);
	TASK_CHECK(std::strcmp(grownView.chunks[0].id, "SSND") == 0);
	TASK_CHECK(std::strcmp(grownView.chunks[1].id, "COMM") == 0);
	TASK_CHECK(std::strcmp(grownView.chunks[2].id, "MARK") == 0);
	TASK_CHECK(std::strcmp(grownView.chunks[3].id, "INST") == 0);
	TASK_CHECK(std::strcmp(grownView.chunks[4].id, "zzT0") == 0);
	const ChunkView *grownComm = findChunk(grownView, "COMM");
	TASK_CHECK(get32(grown, grownComm->data + 2) == 6);
	TASK_CHECK(chunkBytes(grown, grownView.chunks[4]) == trailing);

	/* Shrink again; the metadata chunks move back with the audio. */
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, 2, NULL, 0) ==
		AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 4);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 2) == 3);
	TASK_CHECK(afCloseFile(h) == 0);

	Bytes shrunk = readFile(path);
	TASK_CHECK(shrunk == file);

	unlink(path.c_str());
	return 0;
}

int layoutSampleWidths()
{
	/* 8-bit and 32-bit round out the supported 8/16/24/32-bit set. */
	struct WidthCase
	{
		int width;
		size_t bytesPerSample;
	};
	WidthCase cases[] = { { 8, 1 }, { 32, 4 } };

	for (size_t ci = 0; ci < sizeof (cases) / sizeof (cases[0]); ci++)
	{
		std::string path = makeTempPath();
		TASK_CHECK(!path.empty());

		const int oldFrames = 4;
		const int newFrames = 5;
		Bytes pcm;
		for (int i = 0; i < oldFrames; i++)
		{
			int32_t sample = (i + 1) * (ci == 0 ? 11 : 0x01020304);
			if (cases[ci].width == 8)
				put8(pcm, static_cast<uint8_t>(sample));
			else
				put32(pcm, static_cast<uint32_t>(sample));
		}

		Bytes file = formAiff({
			commChunk(1, oldFrames,
				static_cast<uint16_t>(cases[ci].width)),
			ssndChunk(0, 0, Bytes(), pcm)
		});
		writeFile(path, file);

		AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
		TASK_CHECK(h);
		TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == oldFrames);

		/* Insert one native frame at the tail, then erase the head. */
		Bytes inserted;
		int32_t insertedSample = ci == 0 ? 77 : 0x7A6B5C4D;
		if (cases[ci].width == 8)
			put8(inserted, static_cast<uint8_t>(insertedSample));
		else
			put32(inserted, static_cast<uint32_t>(insertedSample));
		TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, oldFrames, 0,
			inserted.data(), 1) == AF_SUCCEED);
		TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == newFrames);
		TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, 1, NULL, 0) ==
			AF_SUCCEED);
		TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 4);
		TASK_CHECK(afCloseFile(h) == 0);

		Bytes result = readFile(path);
		AiffView view = parseAiff(result);
		const ChunkView *ssnd = findChunk(view, "SSND");
		TASK_CHECK(ssnd != NULL);
		/*
			After dropping the first frame, the surviving payload is
			old frames 1..3 followed by the inserted tail frame.
		*/
		size_t bps = cases[ci].bytesPerSample;
		for (size_t i = 0; i < bps; i++)
			TASK_CHECK(result[ssnd->data + 8 + i] == pcm[bps + i]);
		for (size_t i = 0; i < bps; i++)
			TASK_CHECK(result[ssnd->data + 8 + 3 * bps + i] ==
				inserted[i]);

		unlink(path.c_str());
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* anchors group                                                       */
/* ------------------------------------------------------------------ */

int anchorsMarkerMapping()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	/*
		Markers sit before, at and after the splice point and at the
		audio tail.  Names and ids exercise the Pascal-string path.
	*/
	Bytes markers = markChunk({
		{ 10, 1, "before" },
		{ 20, 2, "at-start" },
		{ 30, 3, "inside" },
		{ 40, 4, "at-erase-end" },
		{ 50, 6, "tail" }
	});
	Bytes pcm = be16Samples({0, 0, 0, 0, 0, 0});
	Bytes file = formAiff({
		commChunk(1, 6, 16), markers,
		ssndChunk(0, 0, Bytes(), pcm)
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);

	/* Pure insertion at frame 2 moves the marker exactly at start. */
	Bytes inserted = be16Samples({7, 7});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 2, 0,
		inserted.data(), 2) == AF_SUCCEED);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 10) == 1);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 20) == 4);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 30) == 5);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 40) == 6);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 50) == 8);

	/* Erase frames 3..5 (three frames); markers inside adsorb. */
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 3, 3, NULL, 0) ==
		AF_SUCCEED);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 10) == 1);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 20) == 3);
	/* Marker 30 was inside the erased range and adsorbs. */
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 30) == 3);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 40) == 3);
	/* Marker 50 shifts and may sit at the audio tail. */
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 50) == 5);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 50) ==
		afGetFrameCount(h, AF_DEFAULT_TRACK));

	/* Marker ids, order and names survive both splices. */
	int ids[8];
	int count = afGetMarkIDs(h, AF_DEFAULT_TRACK, ids);
	TASK_CHECK(count == 5);
	TASK_CHECK(ids[0] == 10 && ids[1] == 20 && ids[2] == 30 &&
		ids[3] == 40 && ids[4] == 50);
	TASK_CHECK(std::strcmp(afGetMarkName(h, AF_DEFAULT_TRACK, 20),
		"at-start") == 0);
	TASK_CHECK(afCloseFile(h) == 0);

	/* The on-disk MARK chunk tells the same story. */
	Bytes result = readFile(path);
	AiffView view = parseAiff(result);
	const ChunkView *mark = findChunk(view, "MARK");
	TASK_CHECK(mark != NULL);
	size_t p = mark->data + 2;
	static const uint32_t expectedPositions[5] = { 1, 3, 3, 3, 5 };
	for (int i = 0; i < 5; i++)
	{
		TASK_CHECK(get16(result, p) == 10 + i * 10);
		TASK_CHECK(get32(result, p + 2) == expectedPositions[i]);
		uint8_t nameLength = result[p + 6];
		p += 7 + nameLength + (nameLength % 2 == 0 ? 1 : 0);
	}

	unlink(path.c_str());
	return 0;
}

int anchorsLoops()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	Bytes markers = markChunk({
		{ 1, 2, "s" }, { 2, 4, "e" },
		{ 3, 0, "rs" }, { 4, 1, "re" }
	});
	InstSpec inst = {
		AF_LOOP_MODE_FORWBAKW, 1, 2,	/* sustain loop */
		AF_LOOP_MODE_FORW, 3, 4		/* release loop */
	};
	Bytes pcm = be16Samples({0, 0, 0, 0, 0, 0});
	Bytes file = formAiff({
		commChunk(1, 6, 16), markers, instChunk(inst),
		ssndChunk(0, 0, Bytes(), pcm)
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);

	/*
		Erase frames 2..4: both sustain markers adsorb to frame 2,
		so that loop's endpoints meet and its mode is turned off.
		The release markers sit before the erased region and keep a
		positive span, so that loop remains active.
	*/
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 2, 3, NULL, 0) ==
		AF_SUCCEED);
	TASK_CHECK(afGetLoopMode(h, AF_DEFAULT_INST, 1) ==
		AF_LOOP_MODE_NOLOOP);
	TASK_CHECK(afGetLoopMode(h, AF_DEFAULT_INST, 2) ==
		AF_LOOP_MODE_FORW);
	TASK_CHECK(afGetLoopStart(h, AF_DEFAULT_INST, 1) == 1);
	TASK_CHECK(afGetLoopEnd(h, AF_DEFAULT_INST, 1) == 2);
	/* Non-loop instrument parameters are unchanged. */
	TASK_CHECK(afGetInstParamLong(h, AF_DEFAULT_INST,
		AF_INST_MIDI_BASENOTE) == 60);
	TASK_CHECK(afGetInstParamLong(h, AF_DEFAULT_INST,
		AF_INST_MIDI_HINOTE) == 127);
	TASK_CHECK(afCloseFile(h) == 0);

	Bytes result = readFile(path);
	AiffView view = parseAiff(result);
	const ChunkView *ic = findChunk(view, "INST");
	TASK_CHECK(ic != NULL);
	TASK_CHECK(get16(result, ic->data + 8) == AF_LOOP_MODE_NOLOOP);
	TASK_CHECK(get16(result, ic->data + 10) == 1);
	TASK_CHECK(get16(result, ic->data + 12) == 2);
	TASK_CHECK(get16(result, ic->data + 14) == AF_LOOP_MODE_FORW);
	/* Base note byte unchanged. */
	TASK_CHECK(result[ic->data] == 60);

	unlink(path.c_str());
	return 0;
}

int anchorsRejections()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	Bytes goodPcm = be16Samples({1, 2, 3, 4});
	Bytes good = formAiff({
		commChunk(1, 4, 16),
		ssndChunk(0, 0, Bytes(), goodPcm)
	});

	struct BadCase
	{
		const char *name;
		Bytes bytes;
	};
	Bytes shortPcm = be16Samples({1, 2, 3});
	BadCase badCases[] =
	{
		{
			"duplicate COMM",
			formAiff({
				commChunk(1, 4, 16), commChunk(1, 4, 16),
				ssndChunk(0, 0, Bytes(), goodPcm)
			})
		},
		{
			"duplicate SSND",
			formAiff({
				commChunk(1, 4, 16),
				ssndChunk(0, 0, Bytes(), goodPcm),
				ssndChunk(0, 0, Bytes(), goodPcm)
			})
		},
		{
			"duplicate marker id",
			formAiff({
				commChunk(1, 4, 16),
				markChunk({ { 1, 0, "a" }, { 1, 1, "b" } }),
				ssndChunk(0, 0, Bytes(), goodPcm)
			})
		},
		{
			"marker beyond tail",
			formAiff({
				commChunk(1, 4, 16),
				markChunk({ { 1, 5, "late" } }),
				ssndChunk(0, 0, Bytes(), goodPcm)
			})
		},
		{
			"dangling active loop",
			formAiff({
				commChunk(1, 4, 16),
				markChunk({ { 1, 0, "s" }, { 2, 1, "e" } }),
				instChunk({ AF_LOOP_MODE_FORW, 1, 9, 0, 0, 0 }),
				ssndChunk(0, 0, Bytes(), goodPcm)
			})
		},
		{
			"inverted loop",
			formAiff({
				commChunk(1, 4, 16),
				markChunk({ { 1, 3, "s" }, { 2, 1, "e" } }),
				instChunk({ AF_LOOP_MODE_FORW, 1, 2, 0, 0, 0 }),
				ssndChunk(0, 0, Bytes(), goodPcm)
			})
		},
		{
			"SSND not whole frames",
			formAiff({
				commChunk(1, 2, 16),
				ssndChunk(0, 0, Bytes(), shortPcm)
			})
		},
		{
			"COMM PCM mismatch",
			formAiff({
				commChunk(1, 9, 16),
				ssndChunk(0, 0, Bytes(), goodPcm)
			})
		}
	};

	for (size_t i = 0; i < sizeof (badCases) / sizeof (badCases[0]); i++)
	{
		writeFile(path, badCases[i].bytes);
		AFfilehandle rejected = afOpenFile(path.c_str(), "r+", NULL);
		TASK_CHECK(rejected == AF_NULL_FILEHANDLE);
		/* Rejection must not truncate or otherwise modify the file. */
		TASK_CHECK(readFile(path) == badCases[i].bytes);
	}

	/* Splice-time rejections on a valid editable file. */
	writeFile(path, good);
	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);
	int16_t readBefore[4] = { 0 };
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, readBefore, 2) == 2);
	TASK_CHECK(afTellFrame(h, AF_DEFAULT_TRACK) == 2);

	Bytes insert = be16Samples({7, 7});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, -1, 0,
		insert.data(), 1) == AF_FAIL);
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, -1, NULL, 0) ==
		AF_FAIL);
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 5, 0,
		insert.data(), 1) == AF_FAIL);
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, 5, NULL, 0) ==
		AF_FAIL);
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, 0, NULL, 1) ==
		AF_FAIL);
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 0, 0,
		insert.data(), AFframecount(1) << 40) == AF_FAIL);

	/* File content, frame count and cursor are all unchanged. */
	TASK_CHECK(readFile(path) == good);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 4);
	TASK_CHECK(afTellFrame(h, AF_DEFAULT_TRACK) == 2);
	int16_t readAfter[2] = { 0 };
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, readAfter, 2) == 2);
	TASK_CHECK(readAfter[0] == 3 && readAfter[1] == 4);
	TASK_CHECK(afCloseFile(h) == 0);

	unlink(path.c_str());
	return 0;
}

/* ------------------------------------------------------------------ */
/* live_handle group                                                   */
/* ------------------------------------------------------------------ */

int liveMultichannelVirtual()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	/* Two channels, 16-bit native big-endian, four frames. */
	std::vector<int16_t> pcm;
	int16_t values[4][2] = {
		{ 100, -100 }, { 200, -200 }, { 300, -300 }, { 400, -400 }
	};
	for (int f = 0; f < 4; f++)
		for (int c = 0; c < 2; c++)
			pcm.push_back(values[f][c]);
	Bytes file = formAiff({
		commChunk(2, 4, 16),
		ssndChunk(0, 0, Bytes(), be16Samples(pcm))
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);
	TASK_CHECK(afGetChannels(h, AF_DEFAULT_TRACK) == 2);

	/*
		Reading 16-bit PCM through a virtual 32-bit format applies
		the library's full-scale mapping, widening each sample by
		2^16; this exercises the conversion pipeline rather than
		assuming a plain zero-extension.
	*/
	const int32_t kWiden = 1 << 16;
	TASK_CHECK(afSetVirtualSampleFormat(h, AF_DEFAULT_TRACK,
		AF_SAMPFMT_TWOSCOMP, 32) == AF_SUCCEED);
	int32_t virtualFrames[4][2];
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, virtualFrames, 4) == 4);
	TASK_CHECK(virtualFrames[1][0] == 200 * kWiden &&
		virtualFrames[1][1] == -200 * kWiden);

	/*
		Splice in native big-endian interleaved bytes (no virtual
		conversion), even while the virtual read format is 32-bit.
	*/
	Bytes inserted = be16Samples({ 250, -250 });
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 2, 0,
		inserted.data(), 1) == AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 5);

	TASK_CHECK(afSeekFrame(h, AF_DEFAULT_TRACK, 0) == 0);
	int32_t after[5][2];
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, after, 5) == 5);
	TASK_CHECK(after[0][0] == 100 * kWiden &&
		after[0][1] == -100 * kWiden);
	TASK_CHECK(after[2][0] == 250 * kWiden &&
		after[2][1] == -250 * kWiden);
	TASK_CHECK(after[3][0] == 300 * kWiden &&
		after[3][1] == -300 * kWiden);
	TASK_CHECK(after[4][0] == 400 * kWiden &&
		after[4][1] == -400 * kWiden);
	TASK_CHECK(afCloseFile(h) == 0);

	/* Reopening gives the same multichannel audio. */
	h = afOpenFile(path.c_str(), "r", NULL);
	TASK_CHECK(h);
	int16_t native[5][2];
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, native, 5) == 5);
	TASK_CHECK(native[2][0] == 250 && native[2][1] == -250);
	TASK_CHECK(native[4][0] == 400 && native[4][1] == -400);
	TASK_CHECK(afCloseFile(h) == 0);

	unlink(path.c_str());
	return 0;
}

int livePrereadCursor()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	std::vector<int16_t> pcm;
	for (int i = 0; i < 8; i++)
		pcm.push_back(static_cast<int16_t>(100 + i));
	Bytes file = formAiff({
		commChunk(1, 8, 16),
		ssndChunk(0, 0, Bytes(), be16Samples(pcm))
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);

	/* Partially read before editing so module buffers hold samples. */
	int16_t prefix[2];
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, prefix, 2) == 2);
	TASK_CHECK(afTellFrame(h, AF_DEFAULT_TRACK) == 2);

	/* Replace frames 3..5 with two new frames. */
	Bytes inserted = be16Samples({900, 901});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 3, 3,
		inserted.data(), 2) == AF_SUCCEED);

	/*
		The cursor at frame 2 is before the splice point, so it is
		left in place rather than being adsorbed.
	*/
	TASK_CHECK(afTellFrame(h, AF_DEFAULT_TRACK) == 2);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 7);

	/* No stale buffered samples may leak across the splice point. */
	int16_t rest[4];
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, rest, 4) == 4);
	TASK_CHECK(rest[0] == 102 && rest[1] == 900);
	TASK_CHECK(rest[2] == 901 && rest[3] == 106);

	/*
		A cursor sitting exactly at a splice start adsorbs to the
		end of the inserted region, matching the marker rule.
	*/
	TASK_CHECK(afSeekFrame(h, AF_DEFAULT_TRACK, 5) == 5);
	Bytes tailInsert = be16Samples({777});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 5, 0,
		tailInsert.data(), 1) == AF_SUCCEED);
	TASK_CHECK(afTellFrame(h, AF_DEFAULT_TRACK) == 6);

	/* Seeking and reading again stay consistent with the new file. */
	TASK_CHECK(afSeekFrame(h, AF_DEFAULT_TRACK, 2) == 2);
	int16_t one[1];
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, one, 1) == 1);
	TASK_CHECK(one[0] == 102);
	TASK_CHECK(afCloseFile(h) == 0);

	/* Close and reopen: identical audio. */
	h = afOpenFile(path.c_str(), "r", NULL);
	TASK_CHECK(h);
	int16_t all[8];
	TASK_CHECK(afReadFrames(h, AF_DEFAULT_TRACK, all, 8) == 8);
	static const int16_t expected[8] =
		{ 100, 101, 102, 900, 901, 777, 106, 107 };
	for (int i = 0; i < 8; i++)
		TASK_CHECK(all[i] == expected[i]);
	TASK_CHECK(afCloseFile(h) == 0);

	unlink(path.c_str());
	return 0;
}

int liveModesAndTailInsert()
{
	std::string path = makeTempPath();
	TASK_CHECK(!path.empty());

	std::vector<int16_t> pcm;
	for (int i = 0; i < 4; i++)
		pcm.push_back(static_cast<int16_t>(i + 1));
	Bytes markers = markChunk({ { 1, 4, "tail" } });
	Bytes file = formAiff({
		commChunk(1, 4, 16), markers,
		ssndChunk(0, 0, Bytes(), be16Samples(pcm))
	});
	writeFile(path, file);

	AFfilehandle h = afOpenFile(path.c_str(), "r+", NULL);
	TASK_CHECK(h);

	/* Ordinary reads, seeks and metadata queries keep working. */
	TASK_CHECK(afGetRate(h, AF_DEFAULT_TRACK) == 44100.0);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 1) == 4);
	TASK_CHECK(afSeekFrame(h, AF_DEFAULT_TRACK, 1) == 1);

	/* afWriteFrames remains refused in edit mode. */
	int16_t denied = 42;
	TASK_CHECK(afWriteFrames(h, AF_DEFAULT_TRACK, &denied, 1) == -1);

	/* Tail insertion; the tail marker moves with the audio end. */
	Bytes inserted = be16Samples({5, 6});
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 4, 0,
		inserted.data(), 2) == AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 6);
	TASK_CHECK(afGetMarkPosition(h, AF_DEFAULT_TRACK, 1) == 6);

	/* A no-op splice counts as success and changes nothing. */
	TASK_CHECK(afSpliceFrames(h, AF_DEFAULT_TRACK, 2, 0, NULL, 0) ==
		AF_SUCCEED);
	TASK_CHECK(afGetFrameCount(h, AF_DEFAULT_TRACK) == 6);
	TASK_CHECK(afCloseFile(h) == 0);

	/* The FD entry point does not gain edit behavior. */
	int fd = ::open(path.c_str(), O_RDONLY);
	TASK_CHECK(fd >= 0);
	TASK_CHECK(afOpenFD(fd, "r+", NULL) == AF_NULL_FILEHANDLE);
	close(fd);

	/* AIFF-C files are rejected for edit opening. */
	std::string aifcPath = makeTempPath();
	TASK_CHECK(!aifcPath.empty());
	AFfilesetup setup = afNewFileSetup();
	TASK_CHECK(setup);
	afInitFileFormat(setup, AF_FILE_AIFFC);
	afInitChannels(setup, AF_DEFAULT_TRACK, 1);
	afInitSampleFormat(setup, AF_DEFAULT_TRACK, AF_SAMPFMT_TWOSCOMP, 16);
	afInitRate(setup, AF_DEFAULT_TRACK, 44100);
	AFfilehandle writer = afOpenFile(aifcPath.c_str(), "w", setup);
	TASK_CHECK(writer);
	afFreeFileSetup(setup);
	int16_t sample = 1;
	TASK_CHECK(afWriteFrames(writer, AF_DEFAULT_TRACK, &sample, 1) == 1);
	TASK_CHECK(afCloseFile(writer) == 0);
	TASK_CHECK(afOpenFile(aifcPath.c_str(), "r+", NULL) ==
		AF_NULL_FILEHANDLE);
	unlink(aifcPath.c_str());

	unlink(path.c_str());
	return 0;
}

} // namespace

const struct task_case task_cases[] =
{
	{ "layout", "odd_payload_and_offset", layoutOddPayload },
	{ "layout", "repeated_edits", layoutRepeatedEdits },
	{ "layout", "empty_file", layoutEmptyFile },
	{ "layout", "chunks_after_ssnd", layoutChunksAfterSsnd },
	{ "layout", "sample_widths_8_32", layoutSampleWidths },

	{ "anchors", "marker_mapping", anchorsMarkerMapping },
	{ "anchors", "loop_collapse", anchorsLoops },
	{ "anchors", "rejections_unchanged", anchorsRejections },

	{ "live_handle", "multichannel_virtual_format", liveMultichannelVirtual },
	{ "live_handle", "preread_cursor", livePrereadCursor },
	{ "live_handle", "modes_tail_insert", liveModesAndTailInsert }
};

const size_t task_case_count =
	sizeof (task_cases) / sizeof (task_cases[0]);
