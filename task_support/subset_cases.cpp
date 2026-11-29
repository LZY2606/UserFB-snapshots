// Tests for the sfotool --subset production code.
//
// Every fixture is assembled here byte by byte and every check parses the
// resulting files independently instead of trusting implementation internals.
// Only the C/C++ standard library is used.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <cmath>
#include <algorithm>
#include <utility>

#include "check.h"
#include "tsf.h"

// The production core is a plain C translation unit built for sfotool. Pull it
// in here so the tests exercise exactly the same source file.
#include "../sfotool/subset.c"

typedef unsigned char Byte;
typedef std::vector<Byte> Bytes;

// ---------------------------------------------------------------------------
// Byte helpers
// ---------------------------------------------------------------------------

static void put16(Bytes &b, unsigned v) { b.push_back((Byte)v); b.push_back((Byte)(v >> 8)); }
static void put32(Bytes &b, unsigned v) { put16(b, v); put16(b, v >> 16); }
static void putName(Bytes &b, const char *s)
{
	size_t n = strlen(s);
	for (int i = 0; i < 20; ++i) b.push_back(i < (int)n ? (Byte)s[i] : 0);
}
static void putTag(Bytes &b, const char *s) { b.insert(b.end(), s, s + 4); }
static unsigned get16(const Bytes &b, size_t off) { return b[off] | ((unsigned)b[off + 1] << 8); }
static size_t nameLen(const Byte *p, size_t cap)
{
	size_t n = 0;
	while (n < cap && p[n]) ++n;
	return n;
}
static unsigned get32(const Bytes &b, size_t off)
{
	return b[off] | ((unsigned)b[off + 1] << 8) | ((unsigned)b[off + 2] << 16) | ((unsigned)b[off + 3] << 24);
}

// A chunk as it appears in the file, including header, pad and raw offset.
struct Chunk
{
	char id[5];
	Bytes payload;
	size_t rawOff, rawLen;
};

static bool tagIs(const Chunk &c, const char *id) { return memcmp(c.id, id, 4) == 0; }

static Bytes rawOf(const Bytes &file, const Chunk &c)
{
	return Bytes(file.begin() + c.rawOff, file.begin() + c.rawOff + c.rawLen);
}

// Walk chunks in [begin,end) of a byte vector. Chunk sizes are little endian
// and odd sizes are followed by one pad byte.
static std::vector<Chunk> walk(const Bytes &file, size_t begin, size_t end)
{
	std::vector<Chunk> out;
	size_t p = begin;
	while (p + 8 <= end)
	{
		Chunk c;
		memcpy(c.id, &file[p], 4);
		c.id[4] = 0;
		unsigned size = get32(file, p + 4);
		c.rawOff = p;
		c.rawLen = 8 + size + (size & 1);
		c.payload.assign(file.begin() + p + 8, file.begin() + p + 8 + size);
		out.push_back(c);
		p = c.rawOff + c.rawLen;
	}
	return out;
}

// Sub chunks of a LIST chunk (payload starts with a four byte type).
static std::vector<Chunk> subChunks(const Bytes &file, const Chunk &list)
{
	return walk(file, list.rawOff + 12, list.rawOff + list.rawLen);
}

static const Chunk *findChunk(const std::vector<Chunk> &v, const char *id)
{
	for (size_t i = 0; i < v.size(); ++i) if (tagIs(v[i], id)) return &v[i];
	return NULL;
}

// ---------------------------------------------------------------------------
// File access
// ---------------------------------------------------------------------------

static std::string tempPath(const char *name)
{
	const char *dir = getenv("TMPDIR");
	std::string p = (dir && *dir) ? dir : ".";
	if (!p.empty() && p[p.size() - 1] != '/') p += '/';
	p += name;
	return p;
}

static bool readFile(const std::string &path, Bytes &out)
{
	FILE *f = fopen(path.c_str(), "rb");
	if (!f) return false;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	out.resize(n > 0 ? (size_t)n : 0);
	if (n > 0 && fread(&out[0], 1, (size_t)n, f) != (size_t)n) { fclose(f); return false; }
	fclose(f);
	return true;
}

static bool writeFile(const std::string &path, const Bytes &data)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (!f) return false;
	if (!data.empty() && fwrite(&data[0], 1, data.size(), f) != data.size()) { fclose(f); return false; }
	fclose(f);
	return true;
}

// Run the production entry point with fixture paths and return its status.
static int runSubset(const std::string &in, const std::string &out, const std::string &list,
					 char *err = NULL, size_t errCap = 0)
{
	char local[256];
	int rc = sfo_subset_file(in.c_str(), out.c_str(), list.c_str(),
							 err ? err : local, err ? errCap : sizeof(local));
	return rc;
}

// ---------------------------------------------------------------------------
// SoundFont building blocks
// ---------------------------------------------------------------------------

static void chunk(Bytes &b, const char *id, const Bytes &payload)
{
	putTag(b, id);
	put32(b, (unsigned)payload.size());
	b.insert(b.end(), payload.begin(), payload.end());
	if (payload.size() & 1) b.push_back(0);
}

static void listChunk(Bytes &b, const char *type, const Bytes &body)
{
	Bytes payload;
	putTag(payload, type);
	payload.insert(payload.end(), body.begin(), body.end());
	chunk(b, "LIST", payload);
}

struct Gen { unsigned oper, amount; Gen(unsigned o = 0, unsigned a = 0) : oper(o), amount(a) {} };
struct Mod { unsigned src, dest, amount, amtSrc, trans; };
struct Bag { unsigned genNdx, modNdx; Bag(unsigned g = 0, unsigned m = 0) : genNdx(g), modNdx(m) {} };
struct PHeader { std::string name; unsigned preset, bank, bagNdx; };
struct IHeader { std::string name; unsigned bagNdx; };
struct SHeader
{
	std::string name;
	unsigned start, end, startLoop, endLoop, sampleRate;
	unsigned originalPitch, pitchCorrection;
	unsigned sampleLink, sampleType;
};

struct Font
{
	std::vector<Gen> pgen, igen;
	std::vector<Mod> pmod, imod;
	std::vector<Bag> pbag, ibag;
	std::vector<PHeader> phdr;
	std::vector<IHeader> inst;
	std::vector<SHeader> shdr;
	Bytes smpl;                        // raw PCM bytes
	std::vector<Bytes> pdtaUnknown;    // raw chunks, in order, after shdr
	std::vector<Bytes> sdtaUnknown;    // raw chunks, in order, after smpl
	std::vector<Bytes> prePdtaUnknown; // raw chunks before phdr
	std::vector<Bytes> preSdtaUnknown; // raw chunks before smpl
	std::vector<Bytes> topUnknown;     // raw top-level chunks, after pdta
};

static Bytes sampleBytes(const std::vector<int> &samples)
{
	Bytes b;
	for (size_t i = 0; i < samples.size(); ++i) put16(b, (unsigned)(short)samples[i]);
	return b;
}

static Bytes encodeShdrRecords(const std::vector<SHeader> &shdr, unsigned terminatorOffset)
{
	Bytes b;
	for (size_t i = 0; i < shdr.size(); ++i)
	{
		putName(b, shdr[i].name.c_str());
		put32(b, shdr[i].start); put32(b, shdr[i].end);
		put32(b, shdr[i].startLoop); put32(b, shdr[i].endLoop);
		put32(b, shdr[i].sampleRate);
		b.push_back((Byte)shdr[i].originalPitch);
		b.push_back((Byte)(signed char)shdr[i].pitchCorrection);
		put16(b, shdr[i].sampleLink); put16(b, shdr[i].sampleType);
	}
	putName(b, "EOS");
	put32(b, terminatorOffset); put32(b, terminatorOffset);
	put32(b, terminatorOffset); put32(b, terminatorOffset);
	put32(b, 0); b.push_back(0); b.push_back(0); put16(b, 0); put16(b, 0);
	return b;
}

static Bytes encodeFont(const Font &f)
{
	Bytes phdr, pbag, pmod, pgen, inst, ibag, imod, igen, shdr, sdtaBody, pdtaBody, all;
	size_t i;

	for (i = 0; i < f.phdr.size(); ++i)
	{
		putName(phdr, f.phdr[i].name.c_str());
		put16(phdr, f.phdr[i].preset);
		put16(phdr, f.phdr[i].bank);
		put16(phdr, f.phdr[i].bagNdx);
		put32(phdr, 0); put32(phdr, 0); put32(phdr, 0);
	}
	putName(phdr, "EOP");
	put16(phdr, 0); put16(phdr, 0); put16(phdr, (unsigned)(f.pbag.size() - 1));
	put32(phdr, 0); put32(phdr, 0); put32(phdr, 0);

	for (i = 0; i < f.pbag.size(); ++i) { put16(pbag, f.pbag[i].genNdx); put16(pbag, f.pbag[i].modNdx); }
	for (i = 0; i < f.pmod.size(); ++i)
	{
		put16(pmod, f.pmod[i].src); put16(pmod, f.pmod[i].dest);
		put16(pmod, f.pmod[i].amount); put16(pmod, f.pmod[i].amtSrc); put16(pmod, f.pmod[i].trans);
	}
	for (i = 0; i < f.pgen.size(); ++i) { put16(pgen, f.pgen[i].oper); put16(pgen, f.pgen[i].amount); }

	for (i = 0; i < f.inst.size(); ++i) { putName(inst, f.inst[i].name.c_str()); put16(inst, f.inst[i].bagNdx); }
	putName(inst, "EOI"); put16(inst, (unsigned)(f.ibag.size() - 1));
	for (i = 0; i < f.ibag.size(); ++i) { put16(ibag, f.ibag[i].genNdx); put16(ibag, f.ibag[i].modNdx); }
	for (i = 0; i < f.imod.size(); ++i)
	{
		put16(imod, f.imod[i].src); put16(imod, f.imod[i].dest);
		put16(imod, f.imod[i].amount); put16(imod, f.imod[i].amtSrc); put16(imod, f.imod[i].trans);
	}
	for (i = 0; i < f.igen.size(); ++i) { put16(igen, f.igen[i].oper); put16(igen, f.igen[i].amount); }

	shdr = encodeShdrRecords(f.shdr, (unsigned)(f.smpl.size() / 2));

	for (i = 0; i < f.preSdtaUnknown.size(); ++i)
		sdtaBody.insert(sdtaBody.end(), f.preSdtaUnknown[i].begin(), f.preSdtaUnknown[i].end());
	chunk(sdtaBody, "smpl", f.smpl);
	for (i = 0; i < f.sdtaUnknown.size(); ++i)
		sdtaBody.insert(sdtaBody.end(), f.sdtaUnknown[i].begin(), f.sdtaUnknown[i].end());

	for (i = 0; i < f.prePdtaUnknown.size(); ++i)
		pdtaBody.insert(pdtaBody.end(), f.prePdtaUnknown[i].begin(), f.prePdtaUnknown[i].end());
	chunk(pdtaBody, "phdr", phdr);
	chunk(pdtaBody, "pbag", pbag);
	chunk(pdtaBody, "pmod", pmod);
	chunk(pdtaBody, "pgen", pgen);
	chunk(pdtaBody, "inst", inst);
	chunk(pdtaBody, "ibag", ibag);
	chunk(pdtaBody, "imod", imod);
	chunk(pdtaBody, "igen", igen);
	chunk(pdtaBody, "shdr", shdr);
	for (i = 0; i < f.pdtaUnknown.size(); ++i)
		pdtaBody.insert(pdtaBody.end(), f.pdtaUnknown[i].begin(), f.pdtaUnknown[i].end());

	listChunk(all, "sdta", sdtaBody);
	listChunk(all, "pdta", pdtaBody);
	for (i = 0; i < f.topUnknown.size(); ++i)
		all.insert(all.end(), f.topUnknown[i].begin(), f.topUnknown[i].end());

	Bytes out, body;
	putTag(body, "sfbk");
	body.insert(body.end(), all.begin(), all.end());
	putTag(out, "RIFF");
	put32(out, (unsigned)body.size());
	out.insert(out.end(), body.begin(), body.end());
	return out;
}

// A raw chunk used for unknown-block tests; content has an odd length.
static Bytes rawChunk(const char *id, const Bytes &payload)
{
	Bytes b;
	putTag(b, id);
	put32(b, (unsigned)payload.size());
	b.insert(b.end(), payload.begin(), payload.end());
	if (payload.size() & 1) b.push_back(0);
	return b;
}
// ---------------------------------------------------------------------------
// Parsed view of a SoundFont, used for independent verification.
// ---------------------------------------------------------------------------

struct ParsedFont
{
	Bytes data;
	std::vector<Chunk> top;
	const Chunk *sdtaList, *pdtaList;
	std::vector<Chunk> sdta, pdta;
	std::vector<Gen> pgen, igen;
	std::vector<Mod> pmod, imod;
	std::vector<Bag> pbag, ibag;
	std::vector<PHeader> phdr;
	std::vector<IHeader> inst;
	std::vector<SHeader> shdr;
	std::vector<short> pcm;
	bool ok;
	ParsedFont() : sdtaList(NULL), pdtaList(NULL), ok(false) {}
};

static bool parseFont(const Bytes &data, ParsedFont &p)
{
	p = ParsedFont();
	p.data = data;
	p.top = walk(data, 12, 8 + (size_t)get32(data, 4));
	for (size_t i = 0; i < p.top.size(); ++i)
	{
		if (!tagIs(p.top[i], "LIST")) continue;
		if (p.top[i].payload.size() >= 4 && memcmp(&p.top[i].payload[0], "sdta", 4) == 0) p.sdtaList = &p.top[i];
		if (p.top[i].payload.size() >= 4 && memcmp(&p.top[i].payload[0], "pdta", 4) == 0) p.pdtaList = &p.top[i];
	}
	if (!p.sdtaList || !p.pdtaList) return false;
	p.sdta = subChunks(data, *p.sdtaList);
	p.pdta = subChunks(data, *p.pdtaList);

	const Chunk *c;
	if ((c = findChunk(p.sdta, "smpl")))
		for (size_t i = 0; i + 1 < c->payload.size(); i += 2)
			p.pcm.push_back((short)(c->payload[i] | (c->payload[i + 1] << 8)));

	if (!(c = findChunk(p.pdta, "phdr"))) return false;
	for (size_t i = 0; i + 38 <= c->payload.size(); i += 38)
	{
		PHeader h;
		h.name.assign((const char *)&c->payload[i], nameLen(&c->payload[i], 20));
		h.preset = get16(c->payload, i + 20);
		h.bank = get16(c->payload, i + 22);
		h.bagNdx = get16(c->payload, i + 24);
		p.phdr.push_back(h);
	}
	if (!(c = findChunk(p.pdta, "pbag"))) return false;
	for (size_t i = 0; i + 4 <= c->payload.size(); i += 4)
		p.pbag.push_back(Bag(get16(c->payload, i), get16(c->payload, i + 2)));
	if (!(c = findChunk(p.pdta, "pmod"))) return false;
	for (size_t i = 0; i + 10 <= c->payload.size(); i += 10)
	{
		Mod m;
		m.src = get16(c->payload, i); m.dest = get16(c->payload, i + 2);
		m.amount = get16(c->payload, i + 4); m.amtSrc = get16(c->payload, i + 6);
		m.trans = get16(c->payload, i + 8);
		p.pmod.push_back(m);
	}
	if (!(c = findChunk(p.pdta, "pgen"))) return false;
	for (size_t i = 0; i + 4 <= c->payload.size(); i += 4)
		p.pgen.push_back(Gen(get16(c->payload, i), get16(c->payload, i + 2)));
	if (!(c = findChunk(p.pdta, "inst"))) return false;
	for (size_t i = 0; i + 22 <= c->payload.size(); i += 22)
	{
		IHeader h;
		h.name.assign((const char *)&c->payload[i], nameLen(&c->payload[i], 20));
		h.bagNdx = get16(c->payload, i + 20);
		p.inst.push_back(h);
	}
	if (!(c = findChunk(p.pdta, "ibag"))) return false;
	for (size_t i = 0; i + 4 <= c->payload.size(); i += 4)
		p.ibag.push_back(Bag(get16(c->payload, i), get16(c->payload, i + 2)));
	if (!(c = findChunk(p.pdta, "imod"))) return false;
	for (size_t i = 0; i + 10 <= c->payload.size(); i += 10)
	{
		Mod m;
		m.src = get16(c->payload, i); m.dest = get16(c->payload, i + 2);
		m.amount = get16(c->payload, i + 4); m.amtSrc = get16(c->payload, i + 6);
		m.trans = get16(c->payload, i + 8);
		p.imod.push_back(m);
	}
	if (!(c = findChunk(p.pdta, "igen"))) return false;
	for (size_t i = 0; i + 4 <= c->payload.size(); i += 4)
		p.igen.push_back(Gen(get16(c->payload, i), get16(c->payload, i + 2)));
	if (!(c = findChunk(p.pdta, "shdr"))) return false;
	for (size_t i = 0; i + 46 <= c->payload.size(); i += 46)
	{
		SHeader h;
		h.name.assign((const char *)&c->payload[i], nameLen(&c->payload[i], 20));
		h.start = get32(c->payload, i + 20);
		h.end = get32(c->payload, i + 24);
		h.startLoop = get32(c->payload, i + 28);
		h.endLoop = get32(c->payload, i + 32);
		h.sampleRate = get32(c->payload, i + 36);
		h.originalPitch = c->payload[i + 40];
		h.pitchCorrection = c->payload[i + 41];
		h.sampleLink = get16(c->payload, i + 42);
		h.sampleType = get16(c->payload, i + 44);
		p.shdr.push_back(h);
	}
	p.ok = true;
	return p.ok;
}

static int presetIndex(const ParsedFont &p, unsigned bank, unsigned preset)
{
	for (size_t i = 0; i + 1 < p.phdr.size(); ++i)
		if (p.phdr[i].bank == bank && p.phdr[i].preset == preset) return (int)i;
	return -1;
}

static int sampleIndex(const ParsedFont &p, const std::string &name)
{
	for (size_t i = 0; i + 1 < p.shdr.size(); ++i)
		if (p.shdr[i].name == name) return (int)i;
	return -1;
}

// ---------------------------------------------------------------------------
// Fixture: the main font used by most cases.
//
// Sample pool layout (sample units, 46 guard points each):
//   s0 [10,60)   guards [60,106)
//   s1 [110,170) guards [170,216)
//   s2 [300,340) guards [340,386)
//   s3 [400,480) guards [480,526)   (overlaps the range s2's guards cover)
//   s4 [700,760) guards [760,806)   (far away)
//   s5 [900,940) guards [940,986)
// ---------------------------------------------------------------------------

// Builds a font with two presets sharing instrument 0, a second instrument used
// only by preset 1, a stereo pair (s4/s5) where only the left side is directly
// referenced, one non-empty preset modulator and one non-empty instrument
// modulator, plus a global and a local zone in both directions.
static Font makeMainFont()
{
	Font f;
	std::vector<int> samples;
	for (int i = 0; i < 1000; ++i) samples.push_back(((i * 37) % 6001) - 3000);
	f.smpl = sampleBytes(samples);

	// Instruments:
	//  0 "Shared" : global zone [attenuation], local zone sampleID 0 (looped),
	//               local zone sampleID 1
	//  1 "Linked" : local zone sampleID 3 (only the LEFT side of a pair)
	//  2 "Extra"  : local zone sampleID 2 (nested inside sample 1's window)
	//  3 "Unused" : sampleID 5 (must vanish)
	// Terminal record.
	f.inst.push_back(IHeader{ "Shared", 0 });
	f.inst.push_back(IHeader{ "Linked", 3 });
	f.inst.push_back(IHeader{ "Extra", 4 });
	f.inst.push_back(IHeader{ "Unused", 5 });
	f.inst.push_back(IHeader{ "EOI", 6 });

	// ibag / igen. Each entry gives the generator range [genNdx, next.genNdx).
	f.ibag.push_back(Bag(0, 0));   // instrument 0 global zone
	f.ibag.push_back(Bag(1, 1));   // instrument 0 local zone -> sample 0 (looped)
	f.ibag.push_back(Bag(4, 1));   // instrument 0 local zone -> sample 1
	f.ibag.push_back(Bag(5, 2));   // instrument 1 local zone -> sample 3 (looped)
	f.ibag.push_back(Bag(8, 2));   // instrument 2 local zone -> sample 2
	f.ibag.push_back(Bag(9, 2));   // instrument 3 local zone -> sample 5
	f.ibag.push_back(Bag(10, 2));  // terminal bag
	f.igen.push_back(Gen(48, 40));     // 0: InitialAttenuation (global)
	f.igen.push_back(Gen(53, 0));      // 1: sampleID 0
	f.igen.push_back(Gen(54, 1));      // 2: sampleModes = loop
	f.igen.push_back(Gen(58, 60));     // 3: overriding root key
	f.igen.push_back(Gen(53, 1));      // 4: sampleID 1
	f.igen.push_back(Gen(53, 3));      // 5: sampleID 3 (left)
	f.igen.push_back(Gen(54, 1));      // 6: sampleModes = loop
	f.igen.push_back(Gen(51, 2));      // 7: coarse tune
	f.igen.push_back(Gen(53, 2));      // 8: sampleID 2
	f.igen.push_back(Gen(53, 5));      // 9: sampleID 5 (unused)
	f.imod.push_back(Mod{ 0x0502, 33, (unsigned)(short)-20, 0, 0 });
	f.imod.push_back(Mod{ 0x0101, 7, 55, 3, 2 });

	// Presets:
	//  0:0 "Lead"  : global zone [attenuation], local zone -> instrument 0
	//  0:1 "Echo"  : local zone -> instrument 1
	//  0:2 "Stack" : local zone -> instrument 0, local zone -> instrument 2
	// Terminal record.
	f.phdr.push_back(PHeader{ "Lead", 0, 0, 0 });
	f.phdr.push_back(PHeader{ "Echo", 1, 0, 2 });
	f.phdr.push_back(PHeader{ "Stack", 2, 0, 3 });
	f.pbag.push_back(Bag(0, 0));   // preset 0 global zone (1 gen)
	f.pbag.push_back(Bag(1, 1));   // preset 0 local zone -> instrument 0
	f.pbag.push_back(Bag(3, 1));   // preset 1 local zone -> instrument 1
	f.pbag.push_back(Bag(4, 1));   // preset 2 local zone -> instrument 0
	f.pbag.push_back(Bag(6, 1));   // preset 2 local zone -> instrument 2
	f.pbag.push_back(Bag(7, 1));   // terminal bag
	f.pgen.push_back(Gen(48, 20));     // 0: InitialAttenuation (global)
	f.pgen.push_back(Gen(43, (0 << 8) | 127)); // 1: key range
	f.pgen.push_back(Gen(41, 0));      // 2: instrument 0
	f.pgen.push_back(Gen(41, 1));      // 3: instrument 1
	f.pgen.push_back(Gen(44, (0 << 8) | 127)); // 4: velocity range
	f.pgen.push_back(Gen(41, 0));      // 5: instrument 0
	f.pgen.push_back(Gen(41, 2));      // 6: instrument 2
	f.pmod.push_back(Mod{ 0x0502, 48, 100, 0, 0 });

	// Samples. Windows and the 46 guard points that follow them:
	//   s0    [ 10,  60) guards [ 60, 106)
	//   s1    [ 70, 480) guards [480, 526)   -- overlaps s0 heavily
	//   s2    [110, 170) guards [170, 216)   -- nested inside s1's window
	//   left  [700, 760) guards [760, 806)   -- far from the rest
	//   right [900, 940) guards [940, 986)   -- far from the rest
	//   unused[850, 880) guards [880, 926)
	f.shdr.push_back(SHeader{ "s0", 10, 60, 20, 50, 22050, 60, 0, 0, 1 });
	f.shdr.push_back(SHeader{ "s1", 70, 480, 80, 470, 22050, 60, 0, 0, 1 });
	f.shdr.push_back(SHeader{ "s2", 110, 170, 120, 160, 22050, 60, 0, 0, 1 });
	f.shdr.push_back(SHeader{ "left", 700, 760, 710, 750, 22050, 60, 0, 4, 1 | 0x0004 });
	f.shdr.push_back(SHeader{ "right", 900, 940, 910, 930, 22050, 60, 0, 3, 1 | 0x0002 });
	f.shdr.push_back(SHeader{ "unused", 850, 880, 855, 875, 22050, 60, 0, 0, 1 });
	return f;
}

// A second, disjoint font to test "all presets kept" and odd unknown chunks.
static Font makeOddFont()
{
	Font f;
	std::vector<int> samples;
	for (int i = 0; i < 600; ++i) samples.push_back((i % 7) * 111 - 333);
	f.smpl = sampleBytes(samples);
	f.inst.push_back(IHeader{ "I0", 0 });
	f.inst.push_back(IHeader{ "EOI", 1 });
	f.ibag.push_back(Bag(0, 0));
	f.ibag.push_back(Bag(1, 1));
	f.igen.push_back(Gen(53, 0));
	f.igen.push_back(Gen(54, 0));
	f.imod.push_back(Mod{ 1, 2, 3, 4, 5 });

	f.phdr.push_back(PHeader{ "Only", 5, 7, 0 });
	f.pbag.push_back(Bag(0, 0));
	f.pbag.push_back(Bag(1, 1));
	f.pgen.push_back(Gen(41, 0));
	f.pmod.push_back(Mod{ 6, 7, 8, 9, 10 });

	f.shdr.push_back(SHeader{ "only", 20, 200, 30, 190, 22050, 62, (unsigned)(signed char)-3, 0, 1 });
	return f;
}

// ---------------------------------------------------------------------------
// Test registration and shared helpers
// ---------------------------------------------------------------------------

static std::string inputPath() { return tempPath("subset_fixture_in.sf2"); }
static std::string outputPath() { return tempPath("subset_fixture_out.sf2"); }

// Write the main fixture, return its parsed form.
static bool loadMain(ParsedFont &inp)
{
	Bytes data = encodeFont(makeMainFont());
	if (!writeFile(inputPath(), data)) return false;
	return parseFont(data, inp);
}

// Independently reproduce which sample windows should survive.
struct Expected
{
	std::vector<int> oldShdr;   // indices into the input shdr
	std::vector<std::string> names;
};

// Compute expected surviving samples using an independent walk of the input.
static Expected expectedFor(const ParsedFont &p, const std::vector<std::pair<unsigned, unsigned> > &presets)
{
	Expected e;
	std::vector<bool> keepInst(p.inst.size() - 1, false);
	std::vector<bool> keepShdr(p.shdr.size() - 1, false);
	for (size_t pi = 0; pi < presets.size(); ++pi)
	{
		int pi2 = presetIndex(p, presets[pi].first, presets[pi].second);
		if (pi2 < 0) continue;
		for (size_t b = p.phdr[pi2].bagNdx; b < p.phdr[pi2 + 1].bagNdx; ++b)
		{
			size_t gf = p.pbag[b].genNdx;
			size_t gl = (b + 1 < p.pbag.size() ? p.pbag[b + 1].genNdx : p.pgen.size());
			for (size_t g = gf; g < gl; ++g)
				if (p.pgen[g].oper == 41) keepInst[p.pgen[g].amount] = true;
		}
	}
	for (size_t i = 0; i + 1 < p.inst.size(); ++i)
	{
		if (!keepInst[i]) continue;
		for (size_t b = p.inst[i].bagNdx; b < p.inst[i + 1].bagNdx; ++b)
		{
			size_t gf = p.ibag[b].genNdx;
			size_t gl = (b + 1 < p.ibag.size() ? p.ibag[b + 1].genNdx : p.igen.size());
			for (size_t g = gf; g < gl; ++g)
				if (p.igen[g].oper == 53) keepShdr[p.igen[g].amount] = true;
		}
	}
	for (size_t i = 0; i + 1 < p.shdr.size(); ++i)
	{
		if (!keepShdr[i]) continue;
		if (p.shdr[i].sampleType & (0x0002 | 0x0004))
			keepShdr[p.shdr[i].sampleLink] = true;
	}
	for (size_t i = 0; i + 1 < p.shdr.size(); ++i)
		if (keepShdr[i]) { e.oldShdr.push_back((int)i); e.names.push_back(p.shdr[i].name); }
	return e;
}

// The exact source ranges [start,end) of the new pool, merged.
static std::vector<std::pair<unsigned, unsigned> > expectedPieces(const ParsedFont &p, const Expected &e)
{
	std::vector<std::pair<unsigned, unsigned> > v;
	for (size_t i = 0; i < e.oldShdr.size(); ++i)
		v.push_back(std::make_pair(p.shdr[e.oldShdr[i]].start, p.shdr[e.oldShdr[i]].end + 46));
	std::sort(v.begin(), v.end());
	std::vector<std::pair<unsigned, unsigned> > merged;
	for (size_t i = 0; i < v.size(); ++i)
	{
		if (!merged.empty() && v[i].first <= merged.back().second)
			merged.back().second = std::max(merged.back().second, v[i].second);
		else
			merged.push_back(v[i]);
	}
	return merged;
}

// Map an old pool position to the new pool through the merged ranges.
static long mapOld(const std::vector<std::pair<unsigned, unsigned> > &pieces, unsigned pos)
{
	unsigned base = 0;
	for (size_t i = 0; i < pieces.size(); ++i)
	{
		if (pos >= pieces[i].first && pos < pieces[i].second)
			return (long)(base + (pos - pieces[i].first));
		base += pieces[i].second - pieces[i].first;
	}
	return -1;
}

// ---------------------------------------------------------------------------
// closure group
// ---------------------------------------------------------------------------

static int case_select_one_preset()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	{
		char err[256];
		int rc = runSubset(inputPath(), outputPath(), "0:0", err, sizeof(err));
		if (rc != 0) fprintf(stderr, "subset error: %s\n", err);
		TASK_CHECK(rc == 0);
	}

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	// One preset in phdr order, bank/preset untouched, terminal record last.
	TASK_CHECK(out.phdr.size() == 2);
	TASK_CHECK(out.phdr[0].name == "Lead");
	TASK_CHECK(out.phdr[0].bank == 0 && out.phdr[0].preset == 0);
	TASK_CHECK(out.phdr[1].bank == 0 && out.phdr[1].preset == 0);

	// Preset 0 has its global zone (1 generator), its local zone (key range
	// plus the instrument reference), and the terminating bag.
	// Each list ends with one zero terminal generator and modulator record.
	TASK_CHECK(out.pbag.size() == 3);
	TASK_CHECK(out.pbag[0].genNdx == 0 && out.pbag[0].modNdx == 0);
	TASK_CHECK(out.pbag[1].genNdx == 1 && out.pbag[1].modNdx == 1);
	TASK_CHECK(out.pbag[2].genNdx == 3 && out.pbag[2].modNdx == 1);
	TASK_CHECK(out.pgen.size() == 4);
	TASK_CHECK(out.pgen[0].oper == 48 && out.pgen[0].amount == 20);
	TASK_CHECK(out.pgen[1].oper == 43);
	TASK_CHECK(out.pgen[2].oper == 41 && out.pgen[2].amount == 0);
	TASK_CHECK(out.pgen[3].oper == 0 && out.pgen[3].amount == 0);
	TASK_CHECK(out.pmod.size() == 2);
	TASK_CHECK(out.pmod[0].src == 0x0502 && out.pmod[0].amount == 100);
	TASK_CHECK(out.pmod[0].dest == 48 && out.pmod[0].amtSrc == 0 && out.pmod[0].trans == 0);
	TASK_CHECK(out.pmod[1].src == 0 && out.pmod[1].dest == 0 && out.pmod[1].amount == 0);

	// Only "Shared" survives, with both its global and both local zones.
	TASK_CHECK(out.inst.size() == 2);
	TASK_CHECK(out.inst[0].name == "Shared");
	TASK_CHECK(out.inst[1].name == "EOI");
	// Instrument 0 keeps its global zone, its looped local zone (3 generators)
	// and the second local zone (1 generator), plus the terminating bag.
	TASK_CHECK(out.ibag.size() == 4);
	TASK_CHECK(out.ibag[0].genNdx == 0);
	TASK_CHECK(out.ibag[1].genNdx == 1);
	TASK_CHECK(out.ibag[2].genNdx == 4);
	TASK_CHECK(out.ibag[3].genNdx == 5);
	TASK_CHECK(out.igen.size() == 6);
	TASK_CHECK(out.igen[0].oper == 48 && out.igen[0].amount == 40);
	TASK_CHECK(out.igen[1].oper == 53 && out.igen[1].amount == 0);
	TASK_CHECK(out.igen[2].oper == 54 && out.igen[2].amount == 1);
	TASK_CHECK(out.igen[4].oper == 53 && out.igen[4].amount == 1);
	TASK_CHECK(out.igen[5].oper == 0 && out.igen[5].amount == 0);
	TASK_CHECK(out.imod.size() == 3);
	TASK_CHECK(out.imod[1].src == 0x0101 && out.imod[1].amount == 55);
	TASK_CHECK(out.imod[2].src == 0 && out.imod[2].amount == 0);

	// Sample 0 and 1 survive, in old shdr order and renumbered.
	TASK_CHECK(out.shdr.size() == 3);
	TASK_CHECK(out.shdr[0].name == "s0");
	TASK_CHECK(out.shdr[1].name == "s1");
	TASK_CHECK(out.shdr[2].name == "EOS");
	TASK_CHECK(out.igen[1].amount == 0 && out.igen[4].amount == 1);
	return 0;
}

static int case_select_second_preset_pulls_link()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:1") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	TASK_CHECK(out.phdr.size() == 2);
	TASK_CHECK(out.phdr[0].name == "Echo" && out.phdr[0].preset == 1);
	TASK_CHECK(out.inst.size() == 2);
	TASK_CHECK(out.inst[0].name == "Linked");
	// Only the left sample is referenced by a zone, but its right partner is
	// pulled in too, right after it in old shdr order.
	TASK_CHECK(out.shdr.size() == 3);
	TASK_CHECK(out.shdr[0].name == "left");
	TASK_CHECK(out.shdr[1].name == "right");
	TASK_CHECK(out.shdr[0].sampleLink == 1);
	TASK_CHECK(out.shdr[1].sampleLink == 0);
	// sampleID must be remapped to the compact shdr index.
	TASK_CHECK(out.igen[0].oper == 53 && out.igen[0].amount == 0);
	return 0;
}

static int case_multiple_presets_in_phdr_order()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	// Select in reverse order; output must still follow phdr order.
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:2,0:0") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	TASK_CHECK(out.phdr.size() == 3);
	TASK_CHECK(out.phdr[0].name == "Lead" && out.phdr[0].preset == 0);
	TASK_CHECK(out.phdr[1].name == "Stack" && out.phdr[1].preset == 2);
	TASK_CHECK(out.phdr[2].name == "EOP");

	// Stack references instrument 0 again and instrument 2; both share sample 0/1/2.
	TASK_CHECK(out.inst.size() == 3);
	TASK_CHECK(out.inst[0].name == "Shared");
	TASK_CHECK(out.inst[1].name == "Extra");
	TASK_CHECK(out.inst[2].name == "EOI");
	TASK_CHECK(out.inst[0].bagNdx == 0);
	TASK_CHECK(out.inst[1].bagNdx == 3);
	TASK_CHECK(out.inst[2].bagNdx == 4);
	TASK_CHECK(out.ibag.size() == 5);

	// Every instrument generator's instrument operand points into the new inst.
	for (size_t i = 0; i < out.pgen.size(); ++i)
		if (out.pgen[i].oper == 41) TASK_CHECK(out.pgen[i].amount < out.inst.size() - 1);

	// Duplicate sample references collapse to one shdr entry.
	TASK_CHECK(out.shdr.size() == 4);
	TASK_CHECK(sampleIndex(out, "s0") == 0);
	TASK_CHECK(sampleIndex(out, "s1") == 1);
	TASK_CHECK(sampleIndex(out, "s2") == 2);
	return 0;
}

static int case_duplicate_selection_collapses()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0,0:0,0:0") == 0);
	ParsedFont out1;
	Bytes b1;
	TASK_CHECK(readFile(outputPath(), b1));
	TASK_CHECK(parseFont(b1, out1));

	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0") == 0);
	ParsedFont out2;
	Bytes b2;
	TASK_CHECK(readFile(outputPath(), b2));
	TASK_CHECK(parseFont(b2, out2));

	TASK_CHECK(out1.phdr.size() == out2.phdr.size());
	TASK_CHECK(out1.pbag.size() == out2.pbag.size());
	TASK_CHECK(out1.pgen.size() == out2.pgen.size());
	TASK_CHECK(b1 == b2);
	return 0;
}

static int case_keep_all_presets()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0,0:1,0:2") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	// Everything that is referenced plus the linked partner survives, the
	// unreferenced "unused" sample and its instrument do not.
	TASK_CHECK(out.phdr.size() == 4);
	TASK_CHECK(out.inst.size() == 4);
	TASK_CHECK(out.shdr.size() == 6);
	TASK_CHECK(sampleIndex(out, "s0") >= 0);
	TASK_CHECK(sampleIndex(out, "s1") >= 0);
	TASK_CHECK(sampleIndex(out, "s2") >= 0);
	TASK_CHECK(sampleIndex(out, "left") >= 0);
	TASK_CHECK(sampleIndex(out, "right") >= 0);
	TASK_CHECK(sampleIndex(out, "unused") < 0);

	// Same preset identities, no renumbering.
	TASK_CHECK(out.phdr[0].bank == 0 && out.phdr[0].preset == 0);
	TASK_CHECK(out.phdr[1].bank == 0 && out.phdr[1].preset == 1);
	TASK_CHECK(out.phdr[2].bank == 0 && out.phdr[2].preset == 2);
	return 0;
}

// ---------------------------------------------------------------------------
// samples group
// ---------------------------------------------------------------------------

static int case_pool_is_repacked()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0,0:1,0:2") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	std::vector<std::pair<unsigned, unsigned> > presets;
	presets.push_back(std::make_pair(0u, 0u));
	presets.push_back(std::make_pair(0u, 1u));
	presets.push_back(std::make_pair(0u, 2u));
	Expected exp = expectedFor(in, presets);
	std::vector<std::pair<unsigned, unsigned> > pieces = expectedPieces(in, exp);

	// "unused" is the only sample that should be gone.
	TASK_CHECK(exp.oldShdr.size() == 5);
	unsigned total = 0;
	for (size_t i = 0; i < pieces.size(); ++i) total += pieces[i].second - pieces[i].first;
	TASK_CHECK(out.pcm.size() == total);

	// The actual PCM bytes must match at the mapped positions, guard points
	// included, and no source range may be duplicated.
	for (size_t i = 0; i < exp.oldShdr.size(); ++i)
	{
		const SHeader &s = in.shdr[exp.oldShdr[i]];
		unsigned n = s.end - s.start + 46;
		for (unsigned k = 0; k < n; ++k)
		{
			long mapped = mapOld(pieces, s.start + k);
			TASK_CHECK(mapped >= 0);
			TASK_CHECK(out.pcm[(size_t)mapped + 0] == in.pcm[s.start + k]);
		}
	}

	// Guard points really are the ones from the source pool, not zeros.
	TASK_CHECK(in.pcm[480] != 0 || in.pcm[481] != 0);
	TASK_CHECK(out.pcm[mapOld(pieces, 480)] == in.pcm[480]);
	TASK_CHECK(out.pcm[mapOld(pieces, 481)] == in.pcm[481]);
	return 0;
}

static int case_overlapping_windows_copy_once()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0,0:2") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	// s0 [10,60) overlaps s1 [70,480) once guards are included (s0 guards end
	// at 106), and s2 [110,170) is nested in s1. Exactly one merged piece.
	std::vector<std::pair<unsigned, unsigned> > presets;
	presets.push_back(std::make_pair(0u, 0u));
	presets.push_back(std::make_pair(0u, 2u));
	Expected exp = expectedFor(in, presets);
	std::vector<std::pair<unsigned, unsigned> > pieces = expectedPieces(in, exp);
	TASK_CHECK(pieces.size() == 1);
	TASK_CHECK(pieces[0].first == 10);
	TASK_CHECK(pieces[0].second == 526);
	TASK_CHECK(out.pcm.size() == 516);

	// The merged copy is a straight slice of the original pool.
	for (size_t i = 0; i < out.pcm.size(); ++i)
		TASK_CHECK(out.pcm[i] == in.pcm[10 + i]);
	return 0;
}

static int case_far_ranges_in_original_order()
{
	Font f;
	std::vector<int> samples;
	for (int i = 0; i < 400; ++i) samples.push_back(i * 7 - 1000);
	f.smpl = sampleBytes(samples);
	f.inst.push_back(IHeader{ "Near", 0 });
	f.inst.push_back(IHeader{ "Far", 1 });
	f.inst.push_back(IHeader{ "EOI", 2 });
	f.ibag.push_back(Bag(0, 0));
	f.ibag.push_back(Bag(1, 0));
	f.ibag.push_back(Bag(2, 0));
	f.igen.push_back(Gen(53, 0));      // Near -> sample 0
	f.igen.push_back(Gen(53, 1));      // Far  -> sample 1
	f.imod.push_back(Mod{ 1, 2, 3, 4, 5 });
	f.phdr.push_back(PHeader{ "Both", 0, 0, 0 });
	f.pbag.push_back(Bag(0, 0));
	f.pbag.push_back(Bag(2, 0));
	f.pgen.push_back(Gen(41, 0));      // Both -> Near
	f.pgen.push_back(Gen(41, 1));      // Both -> Far
	f.pmod.push_back(Mod{ 1, 2, 3, 4, 5 });
	f.shdr.push_back(SHeader{ "first", 0, 10, 2, 8, 22050, 60, 0, 0, 1 });
	f.shdr.push_back(SHeader{ "last", 300, 350, 310, 340, 22050, 60, 0, 0, 1 });

	Bytes data = encodeFont(f);
	ParsedFont in;
	TASK_CHECK(parseFont(data, in));
	TASK_CHECK(writeFile(inputPath(), data));
	{
		char err[256];
		int rc = runSubset(inputPath(), outputPath(), "0:0", err, sizeof(err));
		if (rc) fprintf(stderr, "far subset error: %s\n", err);
		TASK_CHECK(rc == 0);
	}

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	// Ranges are copied once in source order: [0,56) then [300,396).
	TASK_CHECK(out.pcm.size() == 56 + 96);
	for (size_t i = 0; i < 56; ++i) TASK_CHECK(out.pcm[i] == in.pcm[i]);
	for (size_t i = 0; i < 96; ++i) TASK_CHECK(out.pcm[56 + i] == in.pcm[300 + i]);
	TASK_CHECK(out.shdr[0].start == 0);
	TASK_CHECK(out.shdr[0].end == 10);
	TASK_CHECK(out.shdr[1].start == 56);
	TASK_CHECK(out.shdr[1].end == 106);
	TASK_CHECK(out.shdr[2].name == "EOS");
	TASK_CHECK(out.shdr[2].start == 152);
	TASK_CHECK(out.shdr[2].end == 152);
	return 0;
}

static int case_loop_points_shift()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	// s0 start/end/startLoop/endLoop all shift by the same delta, keeping the
	// relative distances that the address generators rely on.
	const SHeader &a = in.shdr[0];
	const SHeader &b = out.shdr[0];
	long delta = (long)b.start - (long)a.start;
	TASK_CHECK(delta == -10); /* the pool now starts at the first kept sample */
	TASK_CHECK((long)b.end - (long)a.end == delta);
	TASK_CHECK((long)b.startLoop - (long)a.startLoop == delta);
	TASK_CHECK((long)b.endLoop - (long)a.endLoop == delta);
	TASK_CHECK(b.sampleRate == a.sampleRate);
	TASK_CHECK(b.originalPitch == a.originalPitch);
	return 0;
}

static int case_unknown_odd_chunks_preserved()
{
	Font f = makeOddFont();
	Bytes oddPayload;
	oddPayload.push_back(0xAB); oddPayload.push_back(0xCD); oddPayload.push_back(0xEF);
	Bytes pdtaJunk = rawChunk("junk", oddPayload);
	Bytes sdtaJunk = rawChunk("xtra", oddPayload);
	Bytes topJunk = rawChunk("LIST", Bytes()); // replaced below
	Bytes infoBody;
	putTag(infoBody, "INFO");
	putTag(infoBody, "IFIL");
	put32(infoBody, 4);
	put16(infoBody, 2); put16(infoBody, 1);
	Bytes infoChunk = rawChunk("LIST", infoBody);
	topJunk = infoChunk;
	f.pdtaUnknown.push_back(pdtaJunk);
	f.sdtaUnknown.push_back(sdtaJunk);
	f.topUnknown.push_back(topJunk);
	f.preSdtaUnknown.push_back(rawChunk("preS", oddPayload));
	f.prePdtaUnknown.push_back(rawChunk("preP", oddPayload));

	Bytes data = encodeFont(f);
	TASK_CHECK(writeFile(inputPath(), data));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "7:5") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	// The unknown sdta chunk is still inside the sdta list, byte for byte.
	const Chunk *sd = findChunk(out.sdta, "xtra");
	TASK_CHECK(sd != NULL);
	TASK_CHECK(sd->payload == oddPayload);
	// Odd-size chunks must leave a zero pad byte behind.
	TASK_CHECK(bytes[sd->rawOff + sd->rawLen - 1] == 0);
	TASK_CHECK(sd->rawLen == 8 + 3 + 1);

	// Unknown chunks that came before the known ones keep their position.
	{
		int preS = -1, smpl = -1, preP = -1, phdr = -1;
		for (size_t i = 0; i < out.sdta.size(); ++i) {
			if (tagIs(out.sdta[i], "preS")) preS = (int)i;
			if (tagIs(out.sdta[i], "smpl")) smpl = (int)i;
		}
		for (size_t i = 0; i < out.pdta.size(); ++i) {
			if (tagIs(out.pdta[i], "preP")) preP = (int)i;
			if (tagIs(out.pdta[i], "phdr")) phdr = (int)i;
		}
		TASK_CHECK(preS >= 0 && preS < smpl);
		TASK_CHECK(preP >= 0 && preP < phdr);
		TASK_CHECK(findChunk(out.sdta, "preS")->payload == oddPayload);
		TASK_CHECK(findChunk(out.pdta, "preP")->payload == oddPayload);
	}

	// The unknown pdta chunk survives after shdr.
	const Chunk *pd = findChunk(out.pdta, "junk");
	TASK_CHECK(pd != NULL);
	TASK_CHECK(pd->payload == oddPayload);
	TASK_CHECK(pd->rawLen == 8 + 3 + 1);

	// The INFO list at top level survives verbatim, including its pad.
	const Chunk *info = NULL;
	for (size_t i = 0; i < out.top.size(); ++i)
		if (tagIs(out.top[i], "LIST") && out.top[i].payload.size() >= 4 && memcmp(&out.top[i].payload[0], "INFO", 4) == 0)
			info = &out.top[i];
	TASK_CHECK(info != NULL);
	TASK_CHECK(info->payload == infoBody);
	TASK_CHECK(rawOf(bytes, *info) == topJunk);

	// The writer emits a fully closed hydra, so the subset can itself be
	// used as input for another subset run and stays byte-identical.
	{
		std::string round = tempPath("subset_fixture_round.sf2");
		Bytes again;
		TASK_CHECK(runSubset(outputPath(), round, "7:5") == 0);
		TASK_CHECK(readFile(round, again));
		TASK_CHECK(again == bytes);
	}
	return 0;
}

// ---------------------------------------------------------------------------
// roundtrip group
// ---------------------------------------------------------------------------

static bool loadMainBytes(Bytes &out)
{
	out = encodeFont(makeMainFont());
	return writeFile(inputPath(), out);
}

// Load two fonts with TinySoundFont, render with an identical plan and compare
// every output sample. The plan crosses the (shifted) loop seam.
static int compareRender(const Bytes &a, const Bytes &b)
{
	tsf *ta = tsf_load_memory(&a[0], (int)a.size());
	tsf *tb = tsf_load_memory(&b[0], (int)b.size());
	TASK_CHECK(ta != NULL);
	TASK_CHECK(tb != NULL);
	TASK_CHECK(tsf_get_presetcount(ta) == tsf_get_presetcount(tb));

	tsf_set_output(ta, TSF_STEREO_INTERLEAVED, 22050, 0);
	tsf_set_output(tb, TSF_STEREO_INTERLEAVED, 22050, 0);

	// Play a few notes on every surviving preset, including note-off in the
	// middle of the rendering so release tails are compared too.
	for (int p = 0; p < tsf_get_presetcount(ta); ++p)
	{
		const int keys[] = { 48, 60, 64, 67 };
		for (int k = 0; k < 4; ++k) tsf_note_on(ta, p, keys[k], 0.9f);
		for (int k = 0; k < 4; ++k) tsf_note_on(tb, p, keys[k], 0.9f);

		// Render in chunks of varying sizes; long enough to run through the
		// loop more than once and to cross the loop seam after it moved.
		static const int chunks[] = { 512, 257, 1024, 333, 700, 1500 };
		for (int c = 0; c < 6; ++c)
		{
			int n = chunks[c];
			std::vector<float> fa((size_t)n * 2, 0.0f), fb((size_t)n * 2, 0.0f);
			tsf_render_float(ta, &fa[0], n, 0);
			tsf_render_float(tb, &fb[0], n, 0);
			for (int i = 0; i < n * 2; ++i)
			{
				TASK_CHECK(std::isfinite(fa[i]) && std::isfinite(fb[i]));
				TASK_CHECK(fa[i] == fb[i]);
			}
			if (c == 3)
			{
				for (int k = 0; k < 4; ++k) { tsf_note_off(ta, p, keys[k]); tsf_note_off(tb, p, keys[k]); }
			}
		}
	}
	tsf_close(ta);
	tsf_close(tb);
	return 0;
}

static int case_roundtrip_one_preset()
{
	Bytes input, output;
	TASK_CHECK(loadMainBytes(input));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0") == 0);
	TASK_CHECK(readFile(outputPath(), output));
	// Compare only the preset that exists in the subset.
	ParsedFont pi, po;
	TASK_CHECK(parseFont(input, pi));
	TASK_CHECK(parseFont(output, po));
	TASK_CHECK(pi.ok && po.ok);
	TASK_CHECK(tsf_get_presetcount(tsf_load_memory(&input[0], (int)input.size())) == 3);

	// Render the same preset from both files.
	tsf *a = tsf_load_memory(&input[0], (int)input.size());
	tsf *b = tsf_load_memory(&output[0], (int)output.size());
	TASK_CHECK(a && b);
	tsf_set_output(a, TSF_STEREO_INTERLEAVED, 22050, 0);
	tsf_set_output(b, TSF_STEREO_INTERLEAVED, 22050, 0);
	int pa = tsf_get_presetindex(a, 0, 0);
	int pb = tsf_get_presetindex(b, 0, 0);
	TASK_CHECK(pa >= 0 && pb >= 0);
	tsf_note_on(a, pa, 60, 1.0f);
	tsf_note_on(b, pb, 60, 1.0f);
	for (int c = 0; c < 8; ++c)
	{
		float fa[512 * 2], fb[512 * 2];
		tsf_render_float(a, fa, 512, 0);
		tsf_render_float(b, fb, 512, 0);
		for (int i = 0; i < 512 * 2; ++i) TASK_CHECK(fa[i] == fb[i]);
		if (c == 5) { tsf_note_off(a, pa, 60); tsf_note_off(b, pb, 60); }
	}
	tsf_close(a);
	tsf_close(b);
	return 0;
}

static int case_roundtrip_all_presets()
{
	Bytes input, output;
	TASK_CHECK(loadMainBytes(input));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0,0:1,0:2") == 0);
	TASK_CHECK(readFile(outputPath(), output));
	return compareRender(input, output);
}

static int case_roundtrip_loop_seam()
{
	// Use a single long looped sample so the render is guaranteed to wrap.
	Font f;
	std::vector<int> samples;
	for (int i = 0; i < 300; ++i) samples.push_back(((i * 97) % 2001) - 1000);
	f.smpl = sampleBytes(samples);
	f.inst.push_back(IHeader{ "Loop", 0 });
	f.inst.push_back(IHeader{ "EOI", 1 });
	f.ibag.push_back(Bag(0, 0));
	f.ibag.push_back(Bag(2, 0));
	f.imod.push_back(Mod{ 1, 2, 3, 4, 5 });
	f.igen.push_back(Gen(53, 0));
	f.igen.push_back(Gen(54, 1));      // loop
	f.phdr.push_back(PHeader{ "Seam", 0, 0, 0 });
	f.pbag.push_back(Bag(0, 0));
	f.pbag.push_back(Bag(1, 0));
	f.pmod.push_back(Mod{ 6, 7, 8, 9, 10 });
	f.pgen.push_back(Gen(41, 0));
	f.shdr.push_back(SHeader{ "wave", 10, 210, 30, 190, 22050, 60, 0, 0, 1 });

	Bytes data = encodeFont(f);
	TASK_CHECK(writeFile(inputPath(), data));
	{
		char err[256];
		int rc = runSubset(inputPath(), outputPath(), "0:0", err, sizeof(err));
		if (rc) fprintf(stderr, "seam subset error: %s\n", err);
		TASK_CHECK(rc == 0);
	}
	Bytes output;
	TASK_CHECK(readFile(outputPath(), output));

	// Both presets are the same identity; compare for many loop wrap-arounds.
	tsf *a = tsf_load_memory(&data[0], (int)data.size());
	tsf *b = tsf_load_memory(&output[0], (int)output.size());
	TASK_CHECK(a && b);
	tsf_set_output(a, TSF_MONO, 22050, 0);
	tsf_set_output(b, TSF_MONO, 22050, 0);
	tsf_note_on(a, 0, 60, 1.0f);
	tsf_note_on(b, 0, 60, 1.0f);
	// 4 seconds at 22050 Hz is many passes over the 160 sample loop.
	int mismatches = 0;
	for (int c = 0; c < 20; ++c)
	{
		float fa[256], fb[256];
		tsf_render_float(a, fa, 256, 0);
		tsf_render_float(b, fb, 256, 0);
		for (int i = 0; i < 256; ++i) if (fa[i] != fb[i]) ++mismatches;
	}
	TASK_CHECK(mismatches == 0);
	TASK_CHECK(tsf_get_presetindex(b, 0, 0) == 0);
	// The subset keeps exactly the same loop distances.
	ParsedFont po;
	TASK_CHECK(parseFont(output, po));
	TASK_CHECK(po.shdr[0].end - po.shdr[0].startLoop == 180);
	tsf_close(a);
	tsf_close(b);
	return 0;
}

// ---------------------------------------------------------------------------
// Error handling / legacy command behaviour
// ---------------------------------------------------------------------------

static int case_error_does_not_clobber()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	// Put a recognizable file at the destination.
	Bytes sentinel;
	putTag(sentinel, "KEEP");
	put32(sentinel, 4);
	sentinel.push_back(1); sentinel.push_back(2); sentinel.push_back(3); sentinel.push_back(4);
	TASK_CHECK(writeFile(outputPath(), sentinel));

	char err[256];
	TASK_CHECK(runSubset(inputPath(), outputPath(), "", err, sizeof(err)) != 0);
	TASK_CHECK(err[0] != '\0');
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0", err, sizeof(err)) != 0);
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:", err, sizeof(err)) != 0);
	TASK_CHECK(runSubset(inputPath(), outputPath(), ":0", err, sizeof(err)) != 0);
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0,", err, sizeof(err)) != 0);
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0;1:1", err, sizeof(err)) != 0);
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0,-1:2", err, sizeof(err)) != 0);
	TASK_CHECK(runSubset(inputPath(), outputPath(), "9:9", err, sizeof(err)) != 0);
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:9", err, sizeof(err)) != 0);

	Bytes after;
	TASK_CHECK(readFile(outputPath(), after));
	TASK_CHECK(after == sentinel);
	return 0;
}

static int case_error_bad_links_and_bags()
{
	Font f = makeOddFont();
	// Break the ibag order.
	f.ibag[0].genNdx = 2;
	f.ibag[0].modNdx = 2;
	Bytes data = encodeFont(f);
	TASK_CHECK(writeFile(inputPath(), data));
	char err[256];
	TASK_CHECK(runSubset(inputPath(), outputPath(), "7:5", err, sizeof(err)) != 0);
	TASK_CHECK(err[0] != '\0');

	// A sample link pointing outside shdr is rejected.
	Font g = makeOddFont();
	g.shdr.clear();
	g.shdr.push_back(SHeader{ "x", 20, 200, 30, 190, 22050, 60, 0, 9, 1 | 0x0004 });
	Bytes gd = encodeFont(g);
	TASK_CHECK(writeFile(inputPath(), gd));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "7:5", err, sizeof(err)) != 0);

	// A sample window past smpl is rejected.
	Font h = makeOddFont();
	h.shdr.clear();
	h.shdr.push_back(SHeader{ "y", 20, 5000, 30, 4000, 22050, 60, 0, 0, 1 });
	Bytes hd = encodeFont(h);
	TASK_CHECK(writeFile(inputPath(), hd));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "7:5", err, sizeof(err)) != 0);
	return 0;
}

static int case_error_unsupported_sample_data()
{
	// sm24 beside a valid smpl chunk.
	Font f = makeOddFont();
	Bytes data = encodeFont(f);
	// Insert an sm24 chunk into the sdta list, after smpl.
	ParsedFont p;
	TASK_CHECK(parseFont(data, p));
	const Chunk *sd = findChunk(p.sdta, "smpl");
	TASK_CHECK(sd != NULL);
	Bytes sm24 = rawChunk("sm24", Bytes(16, 0));
	Bytes patched;
	patched.insert(patched.end(), data.begin(), data.begin() + sd->rawOff + sd->rawLen);
	patched.insert(patched.end(), sm24.begin(), sm24.end());
	patched.insert(patched.end(), data.begin() + sd->rawOff + sd->rawLen, data.end());
	{
		unsigned v = (unsigned)(get32(data, 4) + sm24.size());
		patched[4] = (Byte)v; patched[5] = (Byte)(v >> 8); patched[6] = (Byte)(v >> 16); patched[7] = (Byte)(v >> 24);
	}
	// Fix up the surrounding LIST size as well.
	size_t listOff = p.sdtaList->rawOff;
	{
		unsigned v = (unsigned)(get32(data, listOff + 4) + sm24.size());
		patched[listOff + 4] = (Byte)v; patched[listOff + 5] = (Byte)(v >> 8);
		patched[listOff + 6] = (Byte)(v >> 16); patched[listOff + 7] = (Byte)(v >> 24);
	}
	TASK_CHECK(writeFile(inputPath(), patched));
	char err[256];
	TASK_CHECK(runSubset(inputPath(), outputPath(), "7:5", err, sizeof(err)) != 0);

	// Documented ROM sample types (0x10..0x80) and the common 0x8000 flag.
	{
		const unsigned romFlags[] = { 0x10, 0x20, 0x40, 0x80, 0x8000 };
		for (size_t rf = 0; rf < sizeof(romFlags) / sizeof(romFlags[0]); ++rf)
		{
			Font r = makeOddFont();
			r.shdr[0].sampleType |= romFlags[rf];
			TASK_CHECK(writeFile(inputPath(), encodeFont(r)));
			TASK_CHECK(runSubset(inputPath(), outputPath(), "7:5", err, sizeof(err)) != 0);
		}
	}

	// The compression flag used by TinySoundFont (both 0x10 and 0x20 set).
	Font c = makeOddFont();
	c.shdr[0].sampleType |= 0x0030;
	TASK_CHECK(writeFile(inputPath(), encodeFont(c)));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "7:5", err, sizeof(err)) != 0);
	return 0;
}

static int case_no_loop_sample_points()
{
	// A sample with a 0/0 loop pair means "not looped"; those points stay 0
	// while start/end are still shifted normally.
	Font f = makeOddFont();
	f.shdr.clear();
	f.shdr.push_back(SHeader{ "one", 30, 180, 0, 0, 22050, 60, 0, 0, 1 });
	Bytes data = encodeFont(f);
	TASK_CHECK(writeFile(inputPath(), data));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "7:5") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));
	TASK_CHECK(out.shdr.size() == 2);
	TASK_CHECK(out.shdr[0].startLoop == 0 && out.shdr[0].endLoop == 0);
	TASK_CHECK(out.shdr[0].end - out.shdr[0].start == 150);
	return 0;
}

static int case_legacy_export_command()
{
	// The old positional dump/rebuild form must still work next to --subset.
	Font f = makeOddFont();
	Bytes data = encodeFont(f);
	TASK_CHECK(writeFile(inputPath(), data));

	std::string wav = tempPath("subset_legacy.wav");
	std::string rebuilt = tempPath("subset_legacy_rebuilt.sf2");
	std::string cmd = std::string(getenv("SFOTOOL_BIN") ? getenv("SFOTOOL_BIN") : ".task-build/sfotool")
		+ " " + inputPath() + " " + wav;
	TASK_CHECK(system(cmd.c_str()) == 0);

	Bytes wavData;
	TASK_CHECK(readFile(wav, wavData));
	TASK_CHECK(wavData.size() == 44 + f.smpl.size());
	TASK_CHECK(memcmp(&wavData[0], "RIFF", 4) == 0);
	TASK_CHECK(memcmp(&wavData[8], "WAVE", 4) == 0);
	TASK_CHECK(memcmp(&wavData[36], "data", 4) == 0);
	TASK_CHECK(get32(wavData, 40) == f.smpl.size());
	TASK_CHECK(memcmp(&wavData[44], &f.smpl[0], f.smpl.size()) == 0);

	// Rebuild an SF2 from the dumped WAV and check the sample bytes round-trip.
	std::string cmd2 = std::string(getenv("SFOTOOL_BIN") ? getenv("SFOTOOL_BIN") : ".task-build/sfotool")
		+ " " + inputPath() + " " + wav + " " + rebuilt;
	TASK_CHECK(system(cmd2.c_str()) == 0);
	Bytes outData;
	TASK_CHECK(readFile(rebuilt, outData));
	ParsedFont out;
	TASK_CHECK(parseFont(outData, out));
	TASK_CHECK(out.pcm.size() == f.smpl.size() / 2);
	TASK_CHECK(memcmp(&out.pcm[0], &f.smpl[0], f.smpl.size()) == 0);
	return 0;
}

static int case_unused_sample_and_instrument_dropped()
{
	ParsedFont in;
	TASK_CHECK(loadMain(in));
	TASK_CHECK(runSubset(inputPath(), outputPath(), "0:0") == 0);

	ParsedFont out;
	Bytes bytes;
	TASK_CHECK(readFile(outputPath(), bytes));
	TASK_CHECK(parseFont(bytes, out));

	// "Unused" and its instrument are gone but "Extra" (reachable from Stack
	// only) is gone too when only Lead is selected; the linked right channel
	// stays with the left only when the Linked instrument is selected.
	TASK_CHECK(sampleIndex(out, "unused") < 0);
	TASK_CHECK(sampleIndex(out, "s2") < 0);
	int instNames = 0;
	for (size_t i = 0; i + 1 < out.inst.size(); ++i)
		if (out.inst[i].name == "Unused") ++instNames;
	TASK_CHECK(instNames == 0);

	// Every reference in the output is valid and every bag closes on the
	// terminal generator/modulator record that sits past the last bag.
	TASK_CHECK(out.pbag.back().genNdx == out.pgen.size() - 1);
	TASK_CHECK(out.pbag.back().modNdx == out.pmod.size() - 1);
	TASK_CHECK(out.ibag.back().genNdx == out.igen.size() - 1);
	TASK_CHECK(out.ibag.back().modNdx == out.imod.size() - 1);
	TASK_CHECK(out.pgen.back().oper == 0 && out.pmod.back().src == 0);
	TASK_CHECK(out.igen.back().oper == 0 && out.imod.back().src == 0);
	for (size_t i = 0; i < out.pgen.size(); ++i)
		if (out.pgen[i].oper == 41) TASK_CHECK(out.pgen[i].amount < out.inst.size() - 1);
	for (size_t i = 0; i < out.igen.size(); ++i)
		if (out.igen[i].oper == 53) TASK_CHECK(out.igen[i].amount < out.shdr.size() - 1);
	for (size_t i = 0; i < out.shdr.size(); ++i)
	{
		TASK_CHECK(out.shdr[i].end <= out.pcm.size());
		TASK_CHECK(out.shdr[i].startLoop >= out.shdr[i].start);
		TASK_CHECK(out.shdr[i].endLoop <= out.shdr[i].end);
	}
	return 0;
}

// ---------------------------------------------------------------------------
// Registration (task_cases / task_case_count)
// ---------------------------------------------------------------------------

const struct task_case task_cases[] =
{
	{ "closure",   "select_one_preset",             case_select_one_preset },
	{ "closure",   "select_second_preset_pulls_link", case_select_second_preset_pulls_link },
	{ "closure",   "multiple_presets_in_phdr_order", case_multiple_presets_in_phdr_order },
	{ "closure",   "duplicate_selection_collapses",  case_duplicate_selection_collapses },
	{ "closure",   "keep_all_presets",               case_keep_all_presets },

	{ "samples",   "pool_is_repacked",               case_pool_is_repacked },
	{ "samples",   "overlapping_windows_copy_once",  case_overlapping_windows_copy_once },
	{ "samples",   "far_ranges_in_original_order",   case_far_ranges_in_original_order },
	{ "samples",   "loop_points_shift",              case_loop_points_shift },
	{ "samples",   "unknown_odd_chunks_preserved",   case_unknown_odd_chunks_preserved },
	{ "samples",   "unused_sample_and_instrument_dropped", case_unused_sample_and_instrument_dropped },
	{ "samples",   "no_loop_sample_points",          case_no_loop_sample_points },

	{ "roundtrip", "one_preset",                     case_roundtrip_one_preset },
	{ "roundtrip", "all_presets",                    case_roundtrip_all_presets },
	{ "roundtrip", "loop_seam",                      case_roundtrip_loop_seam },
	{ "roundtrip", "error_does_not_clobber",         case_error_does_not_clobber },
	{ "roundtrip", "error_bad_links_and_bags",       case_error_bad_links_and_bags },
	{ "roundtrip", "error_unsupported_sample_data",  case_error_unsupported_sample_data },
	{ "roundtrip", "legacy_export_command",          case_legacy_export_command },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
