/*
 * SFOTool --subset: keep only the samples reachable from a set of presets.
 *
 * The output is built from the original hydra records (not from TinySoundFont's
 * flattened playback regions). All global and local zones of the selected
 * presets are preserved; the closure over instrument and sampleID references
 * decides which instruments and samples survive. Sample data is repacked into
 * a new pool where every kept sample keeps its original 46 guard samples.
 *
 * Only plain 16-bit PCM SF2 files are handled. sm24, smpo and ROM samples are
 * rejected. No audio device or codec is used.
 */

#include "subset.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef short s16;
typedef unsigned int u32;

enum {
	SFO_GUARD = 46,
	SFO_GEN_INSTRUMENT = 41,
	SFO_GEN_SAMPLE_ID = 53,
	SFO_SHDR_SIZE = 46,
	/* shdr sampleType: 1 = mono, 2 = right, 4 = left, 8 = linked. Types
	   0x10..0x80 are the documented ROM variants, 0x30 is the compression
	   heuristic TinySoundFont uses and 0x8000 is a common ROM flag. */
	SFO_TYPE_ROM = 0x80F0,
	SFO_TYPE_STEREO = 0x0006,
	SFO_TYPE_LEFT = 0x0004,
	SFO_TYPE_RIGHT = 0x0002,
	SFO_TYPE_COMPRESSED = 0x0030
};

struct sfo_gen { u16 oper, amount; };
struct sfo_mod { u16 src, dest; s16 amount; u16 amtSrc, trans; };
struct sfo_bag { u16 genNdx, modNdx; };
struct sfo_phdr { u8 name[20]; u16 preset, bank, bagNdx; u32 library, genre, morphology; };
struct sfo_inst { u8 name[20]; u16 bagNdx; };
struct sfo_shdr {
	u8 name[20];
	u32 start, end, startLoop, endLoop, sampleRate;
	u8 originalPitch; signed char pitchCorrection;
	u16 sampleLink, sampleType;
};

/* Raw bytes of an unknown chunk, including its header and pad byte. */
struct sfo_blob { const u8 *p; size_t n; };
/* One entry of an sdta or pdta list: an unknown chunk kept verbatim, or the
   position of a known chunk that is regenerated (smpl, or one of the hydra
   chunks). */
struct sfo_slot { int isKnown; u8 id[4]; struct sfo_blob raw; };
enum { SFO_ACT_RAW, SFO_ACT_SDTA, SFO_ACT_PDTA };
struct sfo_action { int kind; struct sfo_blob raw; };

/* A source range [start,end) of the old sample pool and its new position. */
struct sfo_piece { u32 start, end, newStart; };

struct sfo_context
{
	/* Original hydra. */
	struct sfo_phdr *oldPhdr;
	size_t oldPhdrCount;
	struct sfo_gen *pgen;
	size_t pgenCount;
	struct sfo_mod *pmod;
	size_t pmodCount;
	struct sfo_bag *pbag;
	size_t pbagCount;

	struct sfo_inst *insts;
	size_t instCount;
	struct sfo_gen *igen;
	size_t igenCount;
	struct sfo_mod *imod;
	size_t imodCount;
	struct sfo_bag *ibag;
	size_t ibagCount;
	struct sfo_shdr *shdr;
	size_t shdrCount;

	const u8 *smpl;
	size_t smplSamples;

	/* Container layout. */
	struct sfo_action *top;
	size_t topCount;
	struct sfo_slot *sdtaSlots;
	size_t sdtaSlotCount;
	struct sfo_slot *pdtaSlots;
	size_t pdtaSlotCount;
	/* Reachability and remapping. */
	u8 *instKeep;
	u8 *shdrKeep;
	long *shdrMap;
	size_t newShdrKeepCount;

	/* New sample pool. */
	struct sfo_piece *pieces;
	size_t pieceCount;
	size_t newSmplSamples;
	u8 *newSmpl;         /* bytes */

	/* New shdr (kept records in old order + terminal). */
	struct sfo_shdr *newShdr;
	size_t newShdrCount;
};

static void sfo_free(struct sfo_context *c)
{
	free(c->oldPhdr); free(c->pgen); free(c->pmod); free(c->pbag);
	free(c->insts); free(c->igen); free(c->imod); free(c->ibag);
	free(c->shdr);
	free(c->top); free(c->sdtaSlots); free(c->pdtaSlots);
	free(c->instKeep); free(c->shdrKeep); free(c->shdrMap);
	free(c->pieces);
	free(c->newSmpl); free(c->newShdr);
	memset(c, 0, sizeof(*c));
}

static int sfo_fail(char *err, size_t cap, const char *msg)
{
	if (err && cap) {
		strncpy(err, msg, cap - 1);
		err[cap - 1] = '\0';
	}
	return 1;
}

/* ---- little endian ------------------------------------------------------ */

static u16 le16(const u8 *p) { return (u16)(p[0] | ((u16)p[1] << 8)); }
static u32 le32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static s16 les16(const u8 *p) { return (s16)le16(p); }

static void put_u16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put_u32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

/* ---- growable byte buffer ---------------------------------------------- */

typedef struct sfo_buf { u8 *data; size_t size, cap; } sfo_buf;

static void buf_free(sfo_buf *b) { free(b->data); memset(b, 0, sizeof(*b)); }

static int buf_reserve(sfo_buf *b, size_t add)
{
	if (add > (size_t)-1 - b->size) return 0;
	if (b->size + add <= b->cap) return 1;
	{
		size_t cap = b->cap ? b->cap : 64;
		u8 *data;
		while (cap < b->size + add) {
			if (cap > (size_t)-1 / 2) { cap = b->size + add; break; }
			cap *= 2;
		}
		data = (u8 *)realloc(b->data, cap);
		if (!data) return 0;
		b->data = data;
		b->cap = cap;
	}
	return 1;
}

static int buf_raw(sfo_buf *b, const void *p, size_t n)
{
	if (!n) return 1;
	if (!buf_reserve(b, n)) return 0;
	memcpy(b->data + b->size, p, n);
	b->size += n;
	return 1;
}

static int buf_head(sfo_buf *b, const char id[4], u32 size)
{
	u8 h[8];
	memcpy(h, id, 4);
	put_u32(h + 4, size);
	return buf_raw(b, h, 8);
}

/* Emit a complete chunk (header, payload and odd-size pad byte). */
static int buf_chunk(sfo_buf *b, const char id[4], const u8 *payload, size_t size)
{
	u8 zero = 0;
	if (size > 0xFFFFFFFFu) return 0;
	if (!buf_head(b, id, (u32)size)) return 0;
	if (!buf_raw(b, payload, size)) return 0;
	if (size & 1u) return buf_raw(b, &zero, 1);
	return 1;
}

/* ---- hydra parsing ------------------------------------------------------ */

struct sfo_layout
{
	const u8 *phdr, *pbag, *pmod, *pgen, *inst, *ibag, *imod, *igen, *shdr;
	u32 phdrSize, pbagSize, pmodSize, pgenSize, instSize, ibagSize, imodSize, igenSize, shdrSize;
};

static int parse_hydra(struct sfo_context *c, const struct sfo_layout *l, char *err, size_t cap)
{
	size_t i;

	if (l->phdrSize % 38 || l->pbagSize % 4 || l->pmodSize % 10 || l->pgenSize % 4 ||
		l->instSize % 22 || l->ibagSize % 4 || l->imodSize % 10 || l->igenSize % 4 ||
		l->shdrSize % SFO_SHDR_SIZE)
		return sfo_fail(err, cap, "malformed pdta chunk size");

	c->oldPhdrCount = l->phdrSize / 38;
	c->pbagCount = l->pbagSize / 4;
	c->pmodCount = l->pmodSize / 10;
	c->pgenCount = l->pgenSize / 4;
	c->instCount = l->instSize / 22;
	c->ibagCount = l->ibagSize / 4;
	c->imodCount = l->imodSize / 10;
	c->igenCount = l->igenSize / 4;
	c->shdrCount = l->shdrSize / SFO_SHDR_SIZE;

	if (c->oldPhdrCount < 2 || c->pbagCount < 1 || c->pmodCount < 1 || c->pgenCount < 1 ||
		c->instCount < 2 || c->ibagCount < 1 || c->imodCount < 1 || c->igenCount < 1 ||
		c->shdrCount < 2)
		return sfo_fail(err, cap, "incomplete hydra");

	c->oldPhdr = (struct sfo_phdr *)malloc(c->oldPhdrCount * sizeof(*c->oldPhdr));
	c->pbag = (struct sfo_bag *)malloc(c->pbagCount * sizeof(*c->pbag));
	c->pmod = (struct sfo_mod *)malloc(c->pmodCount * sizeof(*c->pmod));
	c->pgen = (struct sfo_gen *)malloc(c->pgenCount * sizeof(*c->pgen));
	c->insts = (struct sfo_inst *)malloc(c->instCount * sizeof(*c->insts));
	c->ibag = (struct sfo_bag *)malloc(c->ibagCount * sizeof(*c->ibag));
	c->imod = (struct sfo_mod *)malloc(c->imodCount * sizeof(*c->imod));
	c->igen = (struct sfo_gen *)malloc(c->igenCount * sizeof(*c->igen));
	c->shdr = (struct sfo_shdr *)malloc(c->shdrCount * sizeof(*c->shdr));
	if (!c->oldPhdr || !c->pbag || !c->pmod || !c->pgen || !c->insts ||
		!c->ibag || !c->imod || !c->igen || !c->shdr)
		return sfo_fail(err, cap, "out of memory");

	for (i = 0; i < c->oldPhdrCount; ++i) {
		const u8 *r = l->phdr + i * 38;
		memcpy(c->oldPhdr[i].name, r, 20);
		c->oldPhdr[i].preset = le16(r + 20);
		c->oldPhdr[i].bank = le16(r + 22);
		c->oldPhdr[i].bagNdx = le16(r + 24);
		c->oldPhdr[i].library = le32(r + 26);
		c->oldPhdr[i].genre = le32(r + 30);
		c->oldPhdr[i].morphology = le32(r + 34);
	}
	for (i = 0; i < c->pbagCount; ++i) {
		c->pbag[i].genNdx = le16(l->pbag + i * 4);
		c->pbag[i].modNdx = le16(l->pbag + i * 4 + 2);
	}
	for (i = 0; i < c->pmodCount; ++i) {
		const u8 *r = l->pmod + i * 10;
		c->pmod[i].src = le16(r);
		c->pmod[i].dest = le16(r + 2);
		c->pmod[i].amount = les16(r + 4);
		c->pmod[i].amtSrc = le16(r + 6);
		c->pmod[i].trans = le16(r + 8);
	}
	for (i = 0; i < c->pgenCount; ++i) {
		c->pgen[i].oper = le16(l->pgen + i * 4);
		c->pgen[i].amount = le16(l->pgen + i * 4 + 2);
	}
	for (i = 0; i < c->instCount; ++i) {
		memcpy(c->insts[i].name, l->inst + i * 22, 20);
		c->insts[i].bagNdx = le16(l->inst + i * 22 + 20);
	}
	for (i = 0; i < c->ibagCount; ++i) {
		c->ibag[i].genNdx = le16(l->ibag + i * 4);
		c->ibag[i].modNdx = le16(l->ibag + i * 4 + 2);
	}
	for (i = 0; i < c->imodCount; ++i) {
		const u8 *r = l->imod + i * 10;
		c->imod[i].src = le16(r);
		c->imod[i].dest = le16(r + 2);
		c->imod[i].amount = les16(r + 4);
		c->imod[i].amtSrc = le16(r + 6);
		c->imod[i].trans = le16(r + 8);
	}
	for (i = 0; i < c->igenCount; ++i) {
		c->igen[i].oper = le16(l->igen + i * 4);
		c->igen[i].amount = le16(l->igen + i * 4 + 2);
	}
	for (i = 0; i < c->shdrCount; ++i) {
		const u8 *r = l->shdr + i * SFO_SHDR_SIZE;
		memcpy(c->shdr[i].name, r, 20);
		c->shdr[i].start = le32(r + 20);
		c->shdr[i].end = le32(r + 24);
		c->shdr[i].startLoop = le32(r + 28);
		c->shdr[i].endLoop = le32(r + 32);
		c->shdr[i].sampleRate = le32(r + 36);
		c->shdr[i].originalPitch = r[40];
		c->shdr[i].pitchCorrection = (signed char)r[41];
		c->shdr[i].sampleLink = le16(r + 42);
		c->shdr[i].sampleType = le16(r + 44);
	}
	return 0;
}

/* ---- container parsing -------------------------------------------------- */

static int parse_sf2(struct sfo_context *c, const u8 *data, size_t size, char *err, size_t cap)
{
	const u8 *p, *end;
	u32 riffSize;
	struct sfo_layout layout;
	int haveSdta = 0, havePdta = 0, haveSmpl = 0;

	memset(&layout, 0, sizeof(layout));
	if (size < 12 || memcmp(data, "RIFF", 4) != 0)
		return sfo_fail(err, cap, "not a RIFF file");
	riffSize = le32(data + 4);
	if (riffSize < 4 || (size_t)riffSize + 8 > size)
		return sfo_fail(err, cap, "truncated RIFF file");
	if (memcmp(data + 8, "sfbk", 4) != 0)
		return sfo_fail(err, cap, "not a SoundFont file (missing sfbk)");

	end = data + 8 + riffSize;
	p = data + 12;
	while (p < end) {
		const u8 *chunkStart = p;
		u32 chunkSize;
		char id[4];
		size_t rawLen;
		if ((size_t)(end - p) < 8) return sfo_fail(err, cap, "truncated top-level chunk");
		memcpy(id, p, 4);
		chunkSize = le32(p + 4);
		p += 8;
		if ((size_t)chunkSize > (size_t)(end - p))
			return sfo_fail(err, cap, "top-level chunk extends past the file");
		rawLen = 8 + (size_t)chunkSize + (chunkSize & 1u);
		if (rawLen > (size_t)(end - chunkStart)) return sfo_fail(err, cap, "truncated top-level chunk");

		if (memcmp(id, "LIST", 4) == 0 && chunkSize >= 4) {
			char type[4];
			memcpy(type, p, 4);
			if (memcmp(type, "sdta", 4) == 0) {
				const u8 *q = p + 4, *qEnd = p + chunkSize;
				if (haveSdta) return sfo_fail(err, cap, "multiple sdta lists");
				haveSdta = 1;
				while (q < qEnd) {
					const u8 *subStart = q;
					u32 subSize;
					char sid[4];
					size_t subRaw;
					struct sfo_slot *nslot;
					if ((size_t)(qEnd - q) < 8) return sfo_fail(err, cap, "truncated sdta chunk");
					memcpy(sid, q, 4);
					subSize = le32(q + 4);
					q += 8;
					if ((size_t)subSize > (size_t)(qEnd - q)) return sfo_fail(err, cap, "sdta chunk extends past the list");
					subRaw = 8 + (size_t)subSize + (subSize & 1u);
					if (subRaw > (size_t)(qEnd - subStart)) return sfo_fail(err, cap, "truncated sdta chunk");
					if (memcmp(sid, "sm24", 4) == 0)
						return sfo_fail(err, cap, "24-bit sm24 sample data is not supported");
					if (memcmp(sid, "smpo", 4) == 0)
						return sfo_fail(err, cap, "compressed smpo sample data is not supported");
					nslot = (struct sfo_slot *)realloc(c->sdtaSlots, (c->sdtaSlotCount + 1) * sizeof(*c->sdtaSlots));
					if (!nslot) return sfo_fail(err, cap, "out of memory");
					c->sdtaSlots = nslot;
					if (memcmp(sid, "smpl", 4) == 0) {
						if (haveSmpl) return sfo_fail(err, cap, "multiple smpl chunks");
						if (subSize & 1u) return sfo_fail(err, cap, "smpl data is not 16-bit PCM");
						haveSmpl = 1;
						c->smpl = q;
						c->smplSamples = subSize / 2;
						c->sdtaSlots[c->sdtaSlotCount].isKnown = 1;
					} else {
						c->sdtaSlots[c->sdtaSlotCount].isKnown = 0;
					}
					memcpy(c->sdtaSlots[c->sdtaSlotCount].id, sid, 4);
					c->sdtaSlots[c->sdtaSlotCount].raw.p = subStart;
					c->sdtaSlots[c->sdtaSlotCount].raw.n = subRaw;
					++c->sdtaSlotCount;
					q = subStart + subRaw;
				}
			} else if (memcmp(type, "pdta", 4) == 0) {
				const u8 *q = p + 4, *qEnd = p + chunkSize;
				if (havePdta) return sfo_fail(err, cap, "multiple pdta lists");
				havePdta = 1;
				while (q < qEnd) {
					const u8 *subStart = q;
					u32 subSize;
					char sid[4];
					size_t subRaw;
					const u8 **slot = NULL;
					u32 *slotSize = NULL;
					struct sfo_slot *nslot;
					int known = 1;
					if ((size_t)(qEnd - q) < 8) return sfo_fail(err, cap, "truncated pdta chunk");
					memcpy(sid, q, 4);
					subSize = le32(q + 4);
					q += 8;
					if ((size_t)subSize > (size_t)(qEnd - q)) return sfo_fail(err, cap, "pdta chunk extends past the list");
					subRaw = 8 + (size_t)subSize + (subSize & 1u);
					if (subRaw > (size_t)(qEnd - subStart)) return sfo_fail(err, cap, "truncated pdta chunk");
					if      (memcmp(sid, "phdr", 4) == 0) { slot = &layout.phdr; slotSize = &layout.phdrSize; }
					else if (memcmp(sid, "pbag", 4) == 0) { slot = &layout.pbag; slotSize = &layout.pbagSize; }
					else if (memcmp(sid, "pmod", 4) == 0) { slot = &layout.pmod; slotSize = &layout.pmodSize; }
					else if (memcmp(sid, "pgen", 4) == 0) { slot = &layout.pgen; slotSize = &layout.pgenSize; }
					else if (memcmp(sid, "inst", 4) == 0) { slot = &layout.inst; slotSize = &layout.instSize; }
					else if (memcmp(sid, "ibag", 4) == 0) { slot = &layout.ibag; slotSize = &layout.ibagSize; }
					else if (memcmp(sid, "imod", 4) == 0) { slot = &layout.imod; slotSize = &layout.imodSize; }
					else if (memcmp(sid, "igen", 4) == 0) { slot = &layout.igen; slotSize = &layout.igenSize; }
					else if (memcmp(sid, "shdr", 4) == 0) { slot = &layout.shdr; slotSize = &layout.shdrSize; }
					else known = 0;
					if (known) {
						if (*slot) return sfo_fail(err, cap, "duplicate pdta chunk");
						*slot = q;
						*slotSize = subSize;
					}
					nslot = (struct sfo_slot *)realloc(c->pdtaSlots, (c->pdtaSlotCount + 1) * sizeof(*c->pdtaSlots));
					if (!nslot) return sfo_fail(err, cap, "out of memory");
					c->pdtaSlots = nslot;
					memcpy(c->pdtaSlots[c->pdtaSlotCount].id, sid, 4);
					c->pdtaSlots[c->pdtaSlotCount].isKnown = known;
					c->pdtaSlots[c->pdtaSlotCount].raw.p = subStart;
					c->pdtaSlots[c->pdtaSlotCount].raw.n = subRaw;
					++c->pdtaSlotCount;
					q = subStart + subRaw;
				}
			}
		}
		if (memcmp(id, "LIST", 4) == 0 && chunkSize >= 4 &&
			(memcmp(p, "sdta", 4) == 0 || memcmp(p, "pdta", 4) == 0)) {
			c->top = (struct sfo_action *)realloc(c->top, (c->topCount + 1) * sizeof(*c->top));
			if (!c->top) return sfo_fail(err, cap, "out of memory");
			c->top[c->topCount].kind = (p[0] == 's' ? SFO_ACT_SDTA : SFO_ACT_PDTA);
			c->top[c->topCount].raw.p = NULL;
			c->top[c->topCount].raw.n = 0;
			++c->topCount;
		} else {
			c->top = (struct sfo_action *)realloc(c->top, (c->topCount + 1) * sizeof(*c->top));
			if (!c->top) return sfo_fail(err, cap, "out of memory");
			c->top[c->topCount].kind = SFO_ACT_RAW;
			c->top[c->topCount].raw.p = chunkStart;
			c->top[c->topCount].raw.n = rawLen;
			++c->topCount;
		}
		p = chunkStart + rawLen;
	}

	if (!haveSmpl) return sfo_fail(err, cap, "file has no smpl sample data");
	if (!haveSdta || !havePdta) return sfo_fail(err, cap, "file has no pdta or sdta list");
	if (!layout.phdr || !layout.pbag || !layout.pmod || !layout.pgen || !layout.inst ||
		!layout.ibag || !layout.imod || !layout.igen || !layout.shdr)
		return sfo_fail(err, cap, "incomplete pdta hydra");

	return parse_hydra(c, &layout, err, cap);
}

/* ---- validation --------------------------------------------------------- */

static int check_bags(const struct sfo_bag *bags, size_t bagCount, size_t genCount,
					  size_t modCount, const char *what, char *err, size_t cap)
{
	size_t i;
	for (i = 0; i < bagCount; ++i) {
		if (bags[i].genNdx > genCount || bags[i].modNdx > modCount)
			return sfo_fail(err, cap, what);
		if (i + 1 < bagCount &&
			(bags[i].genNdx > bags[i + 1].genNdx || bags[i].modNdx > bags[i + 1].modNdx))
			return sfo_fail(err, cap, what);
	}
	return 0;
}

static int validate_hydra(struct sfo_context *c, char *err, size_t cap)
{
	size_t i;

	for (i = 0; i + 1 < c->oldPhdrCount; ++i) {
		if (c->oldPhdr[i].bagNdx > c->pbagCount - 1 ||
			c->oldPhdr[i].bagNdx > c->oldPhdr[i + 1].bagNdx)
			return sfo_fail(err, cap, "phdr bag indices are not in order");
	}
	if (c->oldPhdr[c->oldPhdrCount - 1].bagNdx != c->pbagCount - 1)
		return sfo_fail(err, cap, "phdr terminal bag index is invalid");
	for (i = 0; i < c->instCount - 1; ++i) {
		if (c->insts[i].bagNdx > c->ibagCount - 1 ||
			c->insts[i].bagNdx > c->insts[i + 1].bagNdx)
			return sfo_fail(err, cap, "inst bag indices are not in order");
	}
	if (c->insts[c->instCount - 1].bagNdx != c->ibagCount - 1)
		return sfo_fail(err, cap, "inst terminal bag index is invalid");
	if (check_bags(c->pbag, c->pbagCount, c->pgenCount, c->pmodCount,
				   "pbag generator/modulator indices are not in order", err, cap))
		return 1;
	if (check_bags(c->ibag, c->ibagCount, c->igenCount, c->imodCount,
				   "ibag generator/modulator indices are not in order", err, cap))
		return 1;

	for (i = 0; i < c->pgenCount; ++i) {
		if (c->pgen[i].oper == SFO_GEN_INSTRUMENT &&
			c->pgen[i].amount >= c->instCount - 1)
			return sfo_fail(err, cap, "preset references a missing instrument");
	}
	for (i = 0; i < c->igenCount; ++i) {
		if (c->igen[i].oper == SFO_GEN_SAMPLE_ID &&
			c->igen[i].amount >= c->shdrCount - 1)
			return sfo_fail(err, cap, "instrument references a missing sample");
	}

	/* Only plain 16-bit PCM is accepted; stereo pairs must agree through the
	   sampleLink field. */
	for (i = 0; i + 1 < c->shdrCount; ++i) {
		const struct sfo_shdr *s = &c->shdr[i];
		if (s->sampleType & SFO_TYPE_ROM)
			return sfo_fail(err, cap, "ROM samples are not supported");
		if ((s->sampleType & SFO_TYPE_COMPRESSED) == SFO_TYPE_COMPRESSED)
			return sfo_fail(err, cap, "compressed samples are not supported");
		if (s->sampleType & SFO_TYPE_STEREO) {
			u16 link = s->sampleLink;
			if (link >= c->shdrCount - 1 || link == (u16)i)
				return sfo_fail(err, cap, "invalid sample link");
			if (c->shdr[link].sampleLink != (u16)i ||
				!((c->shdr[link].sampleType | s->sampleType) & SFO_TYPE_LEFT) ||
				!((c->shdr[link].sampleType | s->sampleType) & SFO_TYPE_RIGHT))
				return sfo_fail(err, cap, "invalid sample link pair");
		} else if (s->sampleLink != 0) {
			return sfo_fail(err, cap, "invalid sample link on a non-stereo sample");
		}
	}
	return 0;
}

/* ---- preset selection and closure -------------------------------------- */

static int parse_preset_list(const char *list, u16 **outBanks, u16 **outPresets,
							 size_t *outCount, char *err, size_t cap)
{
	const char *p = list;
	size_t n = 0, capn = 0;
	u16 *banks = NULL, *presets = NULL;

	if (!list || !*list) return sfo_fail(err, cap, "empty preset list");
	while (*p) {
		unsigned long bank = 0, preset = 0;
		int digits = 0;
		if (*p < '0' || *p > '9') { free(banks); free(presets); return sfo_fail(err, cap, "malformed preset list"); }
		while (*p >= '0' && *p <= '9') {
			bank = bank * 10 + (unsigned long)(*p - '0');
			++p; ++digits;
			if (bank > 65535ul) { free(banks); free(presets); return sfo_fail(err, cap, "preset list value out of range"); }
		}
		if (*p != ':') { free(banks); free(presets); return sfo_fail(err, cap, "malformed preset list"); }
		++p;
		digits = 0;
		while (*p >= '0' && *p <= '9') {
			preset = preset * 10 + (unsigned long)(*p - '0');
			++p; ++digits;
			if (preset > 65535ul) { free(banks); free(presets); return sfo_fail(err, cap, "preset list value out of range"); }
		}
		if (!digits) { free(banks); free(presets); return sfo_fail(err, cap, "malformed preset list"); }
		if (n == capn) {
			u16 *nb, *np;
			capn = capn ? capn * 2 : 8;
			nb = (u16 *)realloc(banks, capn * sizeof(u16));
			np = (u16 *)realloc(presets, capn * sizeof(u16));
			if (!nb || !np) { free(nb); free(np); return sfo_fail(err, cap, "out of memory"); }
			banks = nb; presets = np;
		}
		banks[n] = (u16)bank;
		presets[n] = (u16)preset;
		++n;
		if (*p == ',') {
			++p;
			if (!*p) { free(banks); free(presets); return sfo_fail(err, cap, "malformed preset list"); }
		} else if (*p) {
			free(banks); free(presets);
			return sfo_fail(err, cap, "malformed preset list");
		}
	}
	*outBanks = banks;
	*outPresets = presets;
	*outCount = n;
	return 0;
}

static int resolve_selection(struct sfo_context *c, const u16 *banks, const u16 *presets,
							 size_t count, u8 *selected, char *err, size_t cap)
{
	size_t i, j;
	for (i = 0; i < count; ++i) {
		int found = 0;
		for (j = 0; j + 1 < c->oldPhdrCount; ++j) {
			if (c->oldPhdr[j].bank == banks[i] && c->oldPhdr[j].preset == presets[i]) {
				selected[j] = 1;
				found = 1;
				break;
			}
		}
		if (!found) return sfo_fail(err, cap, "requested preset does not exist");
	}
	return 0;
}

static int compute_closure(struct sfo_context *c, const u8 *selected, char *err, size_t cap)
{
	size_t i, j, k;
	u8 changed;

	c->instKeep = (u8 *)calloc(c->instCount, 1);
	c->shdrKeep = (u8 *)calloc(c->shdrCount, 1);
	c->shdrMap = (long *)malloc(c->shdrCount * sizeof(long));
	if (!c->instKeep || !c->shdrKeep || !c->shdrMap)
		return sfo_fail(err, cap, "out of memory");
	for (i = 0; i < c->shdrCount; ++i) c->shdrMap[i] = -1;

	for (i = 0; i + 1 < c->oldPhdrCount; ++i) {
		size_t first, last;
		if (!selected[i]) continue;
		first = c->oldPhdr[i].bagNdx;
		last = c->oldPhdr[i + 1].bagNdx;
		if (first > last || last > c->pbagCount) return sfo_fail(err, cap, "preset bag range is invalid");
		for (j = first; j < last; ++j) {
			size_t gf = c->pbag[j].genNdx;
			size_t gl = (j + 1 < c->pbagCount ? c->pbag[j + 1].genNdx : c->pgenCount);
			if (gf > gl || gl > c->pgenCount) return sfo_fail(err, cap, "preset generator range is invalid");
			for (k = gf; k < gl; ++k) {
				if (c->pgen[k].oper == SFO_GEN_INSTRUMENT) {
					u16 idx = c->pgen[k].amount;
					if (idx >= c->instCount - 1) return sfo_fail(err, cap, "preset references a missing instrument");
					c->instKeep[idx] = 1;
				}
			}
		}
	}

	for (i = 0; i + 1 < c->instCount; ++i) {
		size_t first, last;
		if (!c->instKeep[i]) continue;
		first = c->insts[i].bagNdx;
		last = c->insts[i + 1].bagNdx;
		if (first > last || last > c->ibagCount) return sfo_fail(err, cap, "instrument bag range is invalid");
		for (j = first; j < last; ++j) {
			size_t gf = c->ibag[j].genNdx;
			size_t gl = (j + 1 < c->ibagCount ? c->ibag[j + 1].genNdx : c->igenCount);
			if (gf > gl || gl > c->igenCount) return sfo_fail(err, cap, "instrument generator range is invalid");
			for (k = gf; k < gl; ++k) {
				if (c->igen[k].oper == SFO_GEN_SAMPLE_ID) {
					u16 idx = c->igen[k].amount;
					/* Every kept instrument names only valid shdr indices. */
					if (idx >= c->shdrCount - 1) return sfo_fail(err, cap, "instrument references a missing sample");
					c->shdrKeep[idx] = 1;
				}
			}
		}
	}

	/* Close stereo links: a kept side keeps its partner. */
	do {
		changed = 0;
		for (i = 0; i + 1 < c->shdrCount; ++i) {
			u16 link;
			if (!c->shdrKeep[i]) continue;
			if (!(c->shdr[i].sampleType & SFO_TYPE_STEREO)) continue;
			link = c->shdr[i].sampleLink;
			if (link >= c->shdrCount - 1) return sfo_fail(err, cap, "invalid sample link");
			if (!c->shdrKeep[link]) { c->shdrKeep[link] = 1; changed = 1; }
		}
	} while (changed);

	c->newShdrKeepCount = 0;
	for (i = 0; i + 1 < c->shdrCount; ++i) {
		if (c->shdrKeep[i]) c->shdrMap[i] = (long)c->newShdrKeepCount++;
	}
	if (c->newShdrKeepCount >= 65535) return sfo_fail(err, cap, "too many samples");
	return 0;
}

/* ---- sample pool -------------------------------------------------------- */

/* A zero loop pair is the conventional way to say "this sample does not
   loop"; all other loop points must fit inside the playback window. */
static int is_no_loop(const struct sfo_shdr *s)
{
	return s->startLoop == 0 && s->endLoop == 0;
}

static int cmp_piece(const void *a, const void *b)
{
	const struct sfo_piece *x = (const struct sfo_piece *)a, *y = (const struct sfo_piece *)b;
	if (x->start < y->start) return -1;
	if (x->start > y->start) return 1;
	if (x->end < y->end) return -1;
	if (x->end > y->end) return 1;
	return 0;
}

static int build_sample_pool(struct sfo_context *c, char *err, size_t cap)
{
	size_t i, count = 0;
	size_t pool = c->smplSamples;

	c->pieces = (struct sfo_piece *)malloc((c->newShdrKeepCount ? c->newShdrKeepCount : 1) * sizeof(*c->pieces));
	if (!c->pieces) return sfo_fail(err, cap, "out of memory");

	for (i = 0; i + 1 < c->shdrCount; ++i) {
		const struct sfo_shdr *s = &c->shdr[i];
		size_t sourceEnd;
		if (!c->shdrKeep[i]) continue;
		/* Only fonts whose playback window fits in smpl and whose loop window
		   fits in that playback window are supported. The 46 guard points that
		   follow the window must exist in the source pool as well. */
		if (s->start > s->end || s->end > pool)
			return sfo_fail(err, cap, "sample window points outside smpl");
		if (!is_no_loop(s) &&
			(s->startLoop < s->start || s->startLoop > s->endLoop || s->endLoop > s->end))
			return sfo_fail(err, cap, "sample loop window points outside the sample");
		sourceEnd = (size_t)s->end + SFO_GUARD;
		if (sourceEnd > pool)
			return sfo_fail(err, cap, "sample guard points exceed smpl");
		if (s->start > 0xFFFFFFFFu || sourceEnd > 0xFFFFFFFFu)
			return sfo_fail(err, cap, "sample range is too large");
		c->pieces[count].start = s->start;
		c->pieces[count].end = (u32)sourceEnd;
		c->pieces[count].newStart = 0;
		++count;
	}

	if (!count) {
		c->pieceCount = 0;
		c->newSmplSamples = 0;
		c->newSmpl = (u8 *)malloc(1);
		return c->newSmpl ? 0 : sfo_fail(err, cap, "out of memory");
	}

	qsort(c->pieces, count, sizeof(*c->pieces), cmp_piece);

	/* Merge overlapping or touching ranges; each source range is copied once. */
	{
		size_t n = 0;
		for (i = 0; i < count; ++i) {
			if (n && (size_t)c->pieces[i].start <= (size_t)c->pieces[n - 1].end) {
				if (c->pieces[i].end > c->pieces[n - 1].end)
					c->pieces[n - 1].end = c->pieces[i].end;
			} else {
				c->pieces[n++] = c->pieces[i];
			}
		}
		count = n;
	}

	{
		size_t total = 0;
		for (i = 0; i < count; ++i) {
			c->pieces[i].newStart = (u32)total;
			total += (size_t)c->pieces[i].end - c->pieces[i].start;
			if (total > 0x7FFFFFFFu) return sfo_fail(err, cap, "sample pool is too large");
		}
		c->pieceCount = count;
		c->newSmplSamples = total;
		c->newSmpl = (u8 *)calloc(total ? total * 2 : 1, 1);
		if (!c->newSmpl) return sfo_fail(err, cap, "out of memory");
		for (i = 0; i < count; ++i) {
			const struct sfo_piece *pc = &c->pieces[i];
			size_t srcStart = pc->start;
			size_t srcEnd = pc->end > pool ? pool : pc->end;
			size_t dst = (size_t)pc->newStart * 2;
			if (srcEnd > srcStart)
				memcpy(c->newSmpl + dst, c->smpl + srcStart * 2, (srcEnd - srcStart) * 2);
		}
	}
	return 0;
}

static int map_pool_position(const struct sfo_context *c, u32 pos, u32 *out)
{
	size_t i;
	for (i = 0; i < c->pieceCount; ++i) {
		const struct sfo_piece *pc = &c->pieces[i];
		if (pos >= pc->start && pos < pc->end) {
			*out = pc->newStart + (pos - pc->start);
			return 1;
		}
	}
	return 0;
}

static int build_new_shdr(struct sfo_context *c, char *err, size_t cap)
{
	size_t i;

	c->newShdrCount = c->newShdrKeepCount + 1;
	c->newShdr = (struct sfo_shdr *)malloc(c->newShdrCount * sizeof(*c->newShdr));
	if (!c->newShdr) return sfo_fail(err, cap, "out of memory");

	for (i = 0; i + 1 < c->shdrCount; ++i) {
		struct sfo_shdr *d;
		const struct sfo_shdr *s = &c->shdr[i];
		u32 newStart;
		if (!c->shdrKeep[i]) continue;
		if (!map_pool_position(c, s->start, &newStart))
			return sfo_fail(err, cap, "sample start is not covered by the new pool");
		d = &c->newShdr[c->shdrMap[i]];
		*d = *s;
		d->start = newStart;
		d->end = newStart + (s->end - s->start);
		if (is_no_loop(s)) {
			d->startLoop = 0;
			d->endLoop = 0;
		} else {
			d->startLoop = newStart + (s->startLoop - s->start);
			d->endLoop = newStart + (s->endLoop - s->start);
		}
		if (s->sampleType & SFO_TYPE_STEREO) {
			long link = c->shdrMap[s->sampleLink];
			if (link < 0) return sfo_fail(err, cap, "linked sample was not retained");
			d->sampleLink = (u16)link;
		}
	}
	{
		struct sfo_shdr *term = &c->newShdr[c->newShdrCount - 1];
		*term = c->shdr[c->shdrCount - 1];
		term->start = term->end = term->startLoop = term->endLoop = (u32)c->newSmplSamples;
		term->sampleLink = 0;
		term->sampleType = 0;
	}
	return 0;
}

/* ---- new hydra ---------------------------------------------------------- */

struct sfo_newhydra
{
	struct sfo_phdr *phdr; size_t phdrCount;
	struct sfo_bag *pbag; size_t pbagCount;
	struct sfo_gen *pgen; size_t pgenCount;
	struct sfo_mod *pmod; size_t pmodCount;
	struct sfo_inst *inst; size_t instCount;
	struct sfo_bag *ibag; size_t ibagCount;
	struct sfo_gen *igen; size_t igenCount;
	struct sfo_mod *imod; size_t imodCount;
};

static void newhydra_free(struct sfo_newhydra *h) { free(h->phdr); free(h->pbag); free(h->pgen); free(h->pmod); free(h->inst); free(h->ibag); free(h->igen); free(h->imod); memset(h, 0, sizeof(*h)); }

static int build_new_hydra(struct sfo_context *c, const u8 *selected, struct sfo_newhydra *h,
						   char *err, size_t cap)
{
	size_t *instMap = NULL;
	size_t keptPresets = 0, keptInsts = 0;
	size_t pbagCount, pgenData, pmodData;
	size_t ibagCount, igenData, imodData;
	size_t i, j, k;

	memset(h, 0, sizeof(*h));
	for (i = 0; i + 1 < c->oldPhdrCount; ++i) if (selected[i]) ++keptPresets;
	for (i = 0; i + 1 < c->instCount; ++i) if (c->instKeep[i]) ++keptInsts;

	instMap = (size_t *)malloc((c->instCount ? c->instCount : 1) * sizeof(size_t));
	if (!instMap) return sfo_fail(err, cap, "out of memory");
	{
		size_t n = 0;
		for (i = 0; i + 1 < c->instCount; ++i) instMap[i] = c->instKeep[i] ? n++ : (size_t)-1;
		instMap[c->instCount - 1] = n;
	}

	/* ---- preset hydra: count ---- */
	pbagCount = 1; pgenData = 0; pmodData = 0;
	for (i = 0; i + 1 < c->oldPhdrCount; ++i) {
		size_t first, last;
		if (!selected[i]) continue;
		first = c->oldPhdr[i].bagNdx;
		last = c->oldPhdr[i + 1].bagNdx;
		if (first > last || last > c->pbagCount) { free(instMap); return sfo_fail(err, cap, "preset bag range is invalid"); }
		pbagCount += last - first;
		for (j = first; j < last; ++j) {
			size_t gf = c->pbag[j].genNdx;
			size_t gl = (j + 1 < c->pbagCount ? c->pbag[j + 1].genNdx : c->pgenCount);
			size_t mf = c->pbag[j].modNdx;
			size_t ml = (j + 1 < c->pbagCount ? c->pbag[j + 1].modNdx : c->pmodCount);
			if (gf > gl || gl > c->pgenCount || mf > ml || ml > c->pmodCount) {
				free(instMap);
				return sfo_fail(err, cap, "preset zone references are invalid");
			}
			pgenData += gl - gf;
			pmodData += ml - mf;
		}
	}
	if (pbagCount > 65535 || pgenData >= 65535 || pmodData >= 65535) {
		free(instMap);
		return sfo_fail(err, cap, "too many preset records");
	}

	/* Every hydra list ends with one zero generator and modulator record. */
	h->phdrCount = keptPresets + 1;
	h->pbagCount = pbagCount;
	h->pgenCount = pgenData + 1;
	h->pmodCount = pmodData + 1;
	h->phdr = (struct sfo_phdr *)calloc(h->phdrCount, sizeof(*h->phdr));
	h->pbag = (struct sfo_bag *)calloc(h->pbagCount, sizeof(*h->pbag));
	h->pgen = (struct sfo_gen *)calloc(h->pgenCount, sizeof(*h->pgen));
	h->pmod = (struct sfo_mod *)calloc(h->pmodCount, sizeof(*h->pmod));
	if (!h->phdr || !h->pbag || !h->pgen || !h->pmod) { free(instMap); newhydra_free(h); return sfo_fail(err, cap, "out of memory"); }

	{
		size_t bag = 0, gen = 0, mod = 0;
		size_t p = 0;
		for (i = 0; i + 1 < c->oldPhdrCount; ++i) {
			size_t first, last;
			if (!selected[i]) continue;
			first = c->oldPhdr[i].bagNdx;
			last = c->oldPhdr[i + 1].bagNdx;
			h->phdr[p] = c->oldPhdr[i];
			h->phdr[p].bagNdx = (u16)bag;
			for (j = first; j < last; ++j) {
				size_t gf = c->pbag[j].genNdx;
				size_t gl = (j + 1 < c->pbagCount ? c->pbag[j + 1].genNdx : c->pgenCount);
				size_t mf = c->pbag[j].modNdx;
				size_t ml = (j + 1 < c->pbagCount ? c->pbag[j + 1].modNdx : c->pmodCount);
				h->pbag[bag].genNdx = (u16)gen;
				h->pbag[bag].modNdx = (u16)mod;
				++bag;
				for (k = gf; k < gl; ++k) {
					h->pgen[gen] = c->pgen[k];
					if (c->pgen[k].oper == SFO_GEN_INSTRUMENT) {
						u16 idx = c->pgen[k].amount;
						if (idx >= c->instCount - 1 || instMap[idx] == (size_t)-1) {
							free(instMap); newhydra_free(h);
							return sfo_fail(err, cap, "preset references an instrument that was not retained");
						}
						h->pgen[gen].amount = (u16)instMap[idx];
					}
					++gen;
				}
				for (k = mf; k < ml; ++k) h->pmod[mod++] = c->pmod[k];
			}
			++p;
		}
		h->pbag[bag].genNdx = (u16)pgenData;
		h->pbag[bag].modNdx = (u16)pmodData;
		h->phdr[keptPresets].bagNdx = (u16)bag;
		++bag;
		memcpy(h->phdr[keptPresets].name, c->oldPhdr[c->oldPhdrCount - 1].name, 20);
		h->phdr[keptPresets].preset = c->oldPhdr[c->oldPhdrCount - 1].preset;
		h->phdr[keptPresets].bank = c->oldPhdr[c->oldPhdrCount - 1].bank;
		h->phdr[keptPresets].library = c->oldPhdr[c->oldPhdrCount - 1].library;
		h->phdr[keptPresets].genre = c->oldPhdr[c->oldPhdrCount - 1].genre;
		h->phdr[keptPresets].morphology = c->oldPhdr[c->oldPhdrCount - 1].morphology;
		if (bag != h->pbagCount || gen != pgenData || mod != pmodData) {
			free(instMap); newhydra_free(h);
			return sfo_fail(err, cap, "internal preset hydra mismatch");
		}
	}

	/* ---- instrument hydra: count ---- */
	ibagCount = 1; igenData = 0; imodData = 0;
	for (i = 0; i + 1 < c->instCount; ++i) {
		size_t first, last;
		if (!c->instKeep[i]) continue;
		first = c->insts[i].bagNdx;
		last = c->insts[i + 1].bagNdx;
		if (first > last || last > c->ibagCount) { free(instMap); newhydra_free(h); return sfo_fail(err, cap, "instrument bag range is invalid"); }
		ibagCount += last - first;
		for (j = first; j < last; ++j) {
			size_t gf = c->ibag[j].genNdx;
			size_t gl = (j + 1 < c->ibagCount ? c->ibag[j + 1].genNdx : c->igenCount);
			size_t mf = c->ibag[j].modNdx;
			size_t ml = (j + 1 < c->ibagCount ? c->ibag[j + 1].modNdx : c->imodCount);
			if (gf > gl || gl > c->igenCount || mf > ml || ml > c->imodCount) {
				free(instMap); newhydra_free(h);
				return sfo_fail(err, cap, "instrument zone references are invalid");
			}
			igenData += gl - gf;
			imodData += ml - mf;
		}
	}
	if (ibagCount > 65535 || igenData >= 65535 || imodData >= 65535) {
		free(instMap); newhydra_free(h);
		return sfo_fail(err, cap, "too many instrument records");
	}

	h->instCount = keptInsts + 1;
	h->ibagCount = ibagCount;
	h->igenCount = igenData + 1;
	h->imodCount = imodData + 1;
	h->inst = (struct sfo_inst *)calloc(h->instCount, sizeof(*h->inst));
	h->ibag = (struct sfo_bag *)calloc(h->ibagCount, sizeof(*h->ibag));
	h->igen = (struct sfo_gen *)calloc(h->igenCount, sizeof(*h->igen));
	h->imod = (struct sfo_mod *)calloc(h->imodCount, sizeof(*h->imod));
	if (!h->inst || !h->ibag || !h->igen || !h->imod) { free(instMap); newhydra_free(h); return sfo_fail(err, cap, "out of memory"); }

	{
		size_t bag = 0, gen = 0, mod = 0;
		size_t ii = 0;
		for (i = 0; i + 1 < c->instCount; ++i) {
			size_t first, last;
			if (!c->instKeep[i]) continue;
			first = c->insts[i].bagNdx;
			last = c->insts[i + 1].bagNdx;
			h->inst[ii] = c->insts[i];
			h->inst[ii].bagNdx = (u16)bag;
			for (j = first; j < last; ++j) {
				size_t gf = c->ibag[j].genNdx;
				size_t gl = (j + 1 < c->ibagCount ? c->ibag[j + 1].genNdx : c->igenCount);
				size_t mf = c->ibag[j].modNdx;
				size_t ml = (j + 1 < c->ibagCount ? c->ibag[j + 1].modNdx : c->imodCount);
				h->ibag[bag].genNdx = (u16)gen;
				h->ibag[bag].modNdx = (u16)mod;
				++bag;
				for (k = gf; k < gl; ++k) {
					h->igen[gen] = c->igen[k];
					if (c->igen[k].oper == SFO_GEN_SAMPLE_ID) {
						u16 idx = c->igen[k].amount;
						if (idx >= c->shdrCount - 1 || c->shdrMap[idx] < 0) {
							free(instMap); newhydra_free(h);
							return sfo_fail(err, cap, "instrument references a sample that was not retained");
						}
						h->igen[gen].amount = (u16)c->shdrMap[idx];
					}
					++gen;
				}
				for (k = mf; k < ml; ++k) h->imod[mod++] = c->imod[k];
			}
			++ii;
		}
		h->ibag[bag].genNdx = (u16)igenData;
		h->ibag[bag].modNdx = (u16)imodData;
		h->inst[keptInsts] = c->insts[c->instCount - 1];
		h->inst[keptInsts].bagNdx = (u16)bag;
		++bag;
		if (bag != h->ibagCount || gen != igenData || mod != imodData) {
			free(instMap); newhydra_free(h);
			return sfo_fail(err, cap, "internal instrument hydra mismatch");
		}
	}

	free(instMap);
	return 0;
}

/* ---- serialization ------------------------------------------------------ */

static int emit_phdr(sfo_buf *b, const struct sfo_phdr *p, size_t n)
{
	size_t i;
	for (i = 0; i < n; ++i) {
		u8 rec[38];
		memcpy(rec, p[i].name, 20);
		put_u16(rec + 20, p[i].preset);
		put_u16(rec + 22, p[i].bank);
		put_u16(rec + 24, p[i].bagNdx);
		put_u32(rec + 26, p[i].library);
		put_u32(rec + 30, p[i].genre);
		put_u32(rec + 34, p[i].morphology);
		if (!buf_raw(b, rec, sizeof(rec))) return 0;
	}
	return 1;
}

static int emit_bags(sfo_buf *b, const struct sfo_bag *v, size_t n)
{
	size_t i;
	for (i = 0; i < n; ++i) {
		u8 rec[4];
		put_u16(rec, v[i].genNdx);
		put_u16(rec + 2, v[i].modNdx);
		if (!buf_raw(b, rec, sizeof(rec))) return 0;
	}
	return 1;
}

static int emit_gens(sfo_buf *b, const struct sfo_gen *v, size_t n)
{
	size_t i;
	for (i = 0; i < n; ++i) {
		u8 rec[4];
		put_u16(rec, v[i].oper);
		put_u16(rec + 2, v[i].amount);
		if (!buf_raw(b, rec, sizeof(rec))) return 0;
	}
	return 1;
}

static int emit_mods(sfo_buf *b, const struct sfo_mod *v, size_t n)
{
	size_t i;
	for (i = 0; i < n; ++i) {
		u8 rec[10];
		put_u16(rec, v[i].src);
		put_u16(rec + 2, v[i].dest);
		put_u16(rec + 4, (u16)v[i].amount);
		put_u16(rec + 6, v[i].amtSrc);
		put_u16(rec + 8, v[i].trans);
		if (!buf_raw(b, rec, sizeof(rec))) return 0;
	}
	return 1;
}

static int emit_inst(sfo_buf *b, const struct sfo_inst *v, size_t n)
{
	size_t i;
	for (i = 0; i < n; ++i) {
		u8 rec[22];
		memcpy(rec, v[i].name, 20);
		put_u16(rec + 20, v[i].bagNdx);
		if (!buf_raw(b, rec, sizeof(rec))) return 0;
	}
	return 1;
}

static int emit_shdr(sfo_buf *b, const struct sfo_shdr *v, size_t n)
{
	size_t i;
	for (i = 0; i < n; ++i) {
		u8 rec[SFO_SHDR_SIZE];
		memcpy(rec, v[i].name, 20);
		put_u32(rec + 20, v[i].start);
		put_u32(rec + 24, v[i].end);
		put_u32(rec + 28, v[i].startLoop);
		put_u32(rec + 32, v[i].endLoop);
		put_u32(rec + 36, v[i].sampleRate);
		rec[40] = v[i].originalPitch;
		rec[41] = (u8)v[i].pitchCorrection;
		put_u16(rec + 42, v[i].sampleLink);
		put_u16(rec + 44, v[i].sampleType);
		if (!buf_raw(b, rec, sizeof(rec))) return 0;
	}
	return 1;
}

static int emit_chunk_for(const u8 id[4], sfo_buf *b,
						  const sfo_buf *phdr, const sfo_buf *pbag,
						  const sfo_buf *pmod, const sfo_buf *pgen,
						  const sfo_buf *inst, const sfo_buf *ibag,
						  const sfo_buf *imod, const sfo_buf *igen,
						  const sfo_buf *shdr, const u8 *smpl, size_t smplBytes)
{
	if (memcmp(id, "smpl", 4) == 0) return buf_chunk(b, "smpl", smpl, smplBytes);
	if (memcmp(id, "phdr", 4) == 0) return buf_chunk(b, "phdr", phdr->data, phdr->size);
	if (memcmp(id, "pbag", 4) == 0) return buf_chunk(b, "pbag", pbag->data, pbag->size);
	if (memcmp(id, "pmod", 4) == 0) return buf_chunk(b, "pmod", pmod->data, pmod->size);
	if (memcmp(id, "pgen", 4) == 0) return buf_chunk(b, "pgen", pgen->data, pgen->size);
	if (memcmp(id, "inst", 4) == 0) return buf_chunk(b, "inst", inst->data, inst->size);
	if (memcmp(id, "ibag", 4) == 0) return buf_chunk(b, "ibag", ibag->data, ibag->size);
	if (memcmp(id, "imod", 4) == 0) return buf_chunk(b, "imod", imod->data, imod->size);
	if (memcmp(id, "igen", 4) == 0) return buf_chunk(b, "igen", igen->data, igen->size);
	if (memcmp(id, "shdr", 4) == 0) return buf_chunk(b, "shdr", shdr->data, shdr->size);
	return 1;
}

static int emit_list(sfo_buf *list, const char *type,
					 const struct sfo_slot *slots, size_t slotCount,
					 const sfo_buf *phdr, const sfo_buf *pbag,
					 const sfo_buf *pmod, const sfo_buf *pgen,
					 const sfo_buf *inst, const sfo_buf *ibag,
					 const sfo_buf *imod, const sfo_buf *igen,
					 const sfo_buf *shdr, const u8 *smpl, size_t smplBytes)
{
	size_t i;
	if (!buf_raw(list, type, 4)) return 0;
	for (i = 0; i < slotCount; ++i) {
		const struct sfo_slot *s = &slots[i];
		if (s->isKnown) {
			if (!emit_chunk_for(s->id, list, phdr, pbag, pmod, pgen, inst, ibag,
								imod, igen, shdr, smpl, smplBytes)) return 0;
		} else if (!buf_raw(list, s->raw.p, s->raw.n)) {
			return 0;
		}
	}
	return 1;
}

static int serialize(struct sfo_context *c, const struct sfo_newhydra *h, sfo_buf *out,
					 char *err, size_t cap)
{
	sfo_buf sdta = {0,0,0}, pdta = {0,0,0}, body = {0,0,0};
	sfo_buf phdr = {0,0,0}, pbag = {0,0,0}, pmod = {0,0,0}, pgen = {0,0,0};
	sfo_buf inst = {0,0,0}, ibag = {0,0,0}, imod = {0,0,0}, igen = {0,0,0}, shdr = {0,0,0};

	size_t i;
	int ok = 0;

	if (!emit_phdr(&phdr, h->phdr, h->phdrCount) ||
		!emit_bags(&pbag, h->pbag, h->pbagCount) ||
		!emit_gens(&pgen, h->pgen, h->pgenCount) ||
		!emit_mods(&pmod, h->pmod, h->pmodCount) ||
		!emit_inst(&inst, h->inst, h->instCount) ||
		!emit_bags(&ibag, h->ibag, h->ibagCount) ||
		!emit_gens(&igen, h->igen, h->igenCount) ||
		!emit_mods(&imod, h->imod, h->imodCount) ||
		!emit_shdr(&shdr, c->newShdr, c->newShdrCount))
		goto out;

	/* Rebuild both lists, keeping unknown chunks and their positions. */
	if (c->newSmplSamples > 0x7FFFFFFFu) goto out;
	if (!emit_list(&sdta, "sdta", c->sdtaSlots, c->sdtaSlotCount,
				   &phdr, &pbag, &pmod, &pgen, &inst, &ibag, &imod, &igen, &shdr,
				   c->newSmpl, c->newSmplSamples * 2))
		goto out;
	if (!emit_list(&pdta, "pdta", c->pdtaSlots, c->pdtaSlotCount,
				   &phdr, &pbag, &pmod, &pgen, &inst, &ibag, &imod, &igen, &shdr,
				   c->newSmpl, c->newSmplSamples * 2))
		goto out;

	for (i = 0; i < c->topCount; ++i) {
		const struct sfo_action *a = &c->top[i];
		if (a->kind == SFO_ACT_RAW) {
			if (!buf_raw(&body, a->raw.p, a->raw.n)) goto out;
		} else {
			const sfo_buf *inner = (a->kind == SFO_ACT_SDTA ? &sdta : &pdta);
			if (!buf_chunk(&body, "LIST", inner->data, inner->size)) goto out;
		}
	}

	{
		u8 riff[12];
		memcpy(riff, "RIFF", 4);
		put_u32(riff + 4, (u32)(4 + body.size));
		memcpy(riff + 8, "sfbk", 4);
		if (!buf_raw(out, riff, sizeof(riff))) goto out;
		if (!buf_raw(out, body.data, body.size)) goto out;
	}
	ok = 1;

out:
	buf_free(&sdta); buf_free(&pdta); buf_free(&body);
	buf_free(&phdr); buf_free(&pbag); buf_free(&pmod); buf_free(&pgen);
	buf_free(&inst); buf_free(&ibag); buf_free(&imod); buf_free(&igen); buf_free(&shdr);
	if (!ok) sfo_fail(err, cap, "out of memory while writing the output");
	return ok ? 0 : 1;
}

/* ---- entry point -------------------------------------------------------- */

static int read_file(const char *path, u8 **out, size_t *outSize, char *err, size_t cap)
{
	FILE *f = fopen(path, "rb");
	long size;
	u8 *data;
	if (!f) return sfo_fail(err, cap, "unable to open the input file");
	if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return sfo_fail(err, cap, "unable to read the input file");
	}
	data = (u8 *)malloc((size_t)size ? (size_t)size : 1);
	if (!data) { fclose(f); return sfo_fail(err, cap, "out of memory"); }
	if ((size_t)size && fread(data, 1, (size_t)size, f) != (size_t)size) {
		free(data); fclose(f);
		return sfo_fail(err, cap, "unable to read the input file");
	}
	fclose(f);
	*out = data;
	*outSize = (size_t)size;
	return 0;
}

int sfo_subset_file(const char *input_path, const char *output_path,
					const char *preset_list, char *err, size_t err_cap)
{
	struct sfo_context c;
	struct sfo_newhydra h;
	sfo_buf out = {0,0,0};
	u8 *data = NULL, *selected = NULL;
	size_t dataSize = 0, listCount = 0;
	u16 *banks = NULL, *presets = NULL;
	FILE *f = NULL;
	int rc = 1;

	memset(&c, 0, sizeof(c));
	memset(&h, 0, sizeof(h));
	if (err && err_cap) err[0] = '\0';

	if (parse_preset_list(preset_list, &banks, &presets, &listCount, err, err_cap)) goto done;
	if (read_file(input_path, &data, &dataSize, err, err_cap)) goto done;
	if (parse_sf2(&c, data, dataSize, err, err_cap)) goto done;
	if (validate_hydra(&c, err, err_cap)) goto done;

	selected = (u8 *)calloc(c.oldPhdrCount, 1);
	if (!selected) { sfo_fail(err, err_cap, "out of memory"); goto done; }
	if (resolve_selection(&c, banks, presets, listCount, selected, err, err_cap)) goto done;
	if (compute_closure(&c, selected, err, err_cap)) goto done;
	if (build_sample_pool(&c, err, err_cap)) goto done;
	if (build_new_shdr(&c, err, err_cap)) goto done;
	if (build_new_hydra(&c, selected, &h, err, err_cap)) goto done;
	if (serialize(&c, &h, &out, err, err_cap)) goto done;

	/* Write to a sibling temporary file and rename it into place so a failure
	   never leaves a half-written or clobbered destination. */
	{
		size_t plen = strlen(output_path);
		char *tmp = (char *)malloc(plen + 8);
		int wrote;
		if (!tmp) { sfo_fail(err, err_cap, "out of memory"); goto done; }
		memcpy(tmp, output_path, plen);
		memcpy(tmp + plen, ".tmp", 5);
		f = fopen(tmp, "wb");
		if (!f) { free(tmp); sfo_fail(err, err_cap, "unable to open the output file"); goto done; }
		wrote = (out.size == 0 || fwrite(out.data, 1, out.size, f) == out.size);
		if (fclose(f) != 0) wrote = 0;
		f = NULL;
		if (!wrote) {
			remove(tmp);
			free(tmp);
			sfo_fail(err, err_cap, "unable to write the output file");
			goto done;
		}
		if (rename(tmp, output_path) != 0) {
			remove(tmp);
			free(tmp);
			sfo_fail(err, err_cap, "unable to replace the output file");
			goto done;
		}
		free(tmp);
	}
	rc = 0;

done:
	if (f) fclose(f);
	buf_free(&out);
	free(data); free(selected); free(banks); free(presets);
	newhydra_free(&h);
	sfo_free(&c);
	return rc;
}
