// Regression tests for the checked, asynchronous fontstash upload backend.
// Built by task_support/check.sh with TASK_CHECK force-included and main
// renamed to task_user_main; run standalone through task_support/test_runner.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define FONS_VERTEX_COUNT 18
#define FONTSTASH_IMPLEMENTATION
#include "fontstash.h"
#include "check.h"

#define FONT_PATH "example/DroidSerif-Regular.ttf"

typedef struct
{
	int accept;
	int updates;
	int draws;
	int rects[32][4];
	int nrects;
	int vertCounts[32];
	int nvertCounts;
	float positions[2048];
	int floats;
	float uvs[2048];
	int uvfloats;
	char order[64];
	int orderLen;
} Trace;

static void traceRect(Trace* t, int* rect)
{
	TASK_CHECK(rect != NULL);
	TASK_CHECK(rect[0] < rect[2] && rect[1] < rect[3]);
	TASK_CHECK(t->nrects < 32);
	memcpy(t->rects[t->nrects], rect, sizeof(int) * 4);
	t->nrects++;
}

static int checkedUpdate(void* p, int* rect, const unsigned char* data)
{
	Trace* t = (Trace*)p;
	TASK_CHECK(data != NULL);
	traceRect(t, rect);
	t->updates++;
	TASK_CHECK(t->orderLen < 63);
	t->order[t->orderLen++] = 'u';
	return t->accept;
}

static void syncUpdate(void* p, int* rect, const unsigned char* data)
{
	Trace* t = (Trace*)p;
	TASK_CHECK(data != NULL);
	traceRect(t, rect);
	t->updates++;
	TASK_CHECK(t->orderLen < 63);
	t->order[t->orderLen++] = 'u';
}

static void traceDraw(void* p, const float* verts, const float* uv,
                      const unsigned int* colors, int nverts)
{
	Trace* t = (Trace*)p;
	int i;
	TASK_CHECK(verts != NULL && uv != NULL && colors != NULL && nverts > 0);
	TASK_CHECK(nverts <= FONS_VERTEX_COUNT);
	TASK_CHECK(nverts % 6 == 0);
	TASK_CHECK(t->nvertCounts < 32);
	t->vertCounts[t->nvertCounts++] = nverts;
	for (i = 0; i < nverts * 2; i++) {
		TASK_CHECK(t->floats < (int)(sizeof(t->positions) / sizeof(t->positions[0])));
		t->positions[t->floats++] = verts[i];
		TASK_CHECK(t->uvfloats < (int)(sizeof(t->uvs) / sizeof(t->uvs[0])));
		t->uvs[t->uvfloats++] = uv[i];
	}
	t->draws++;
	TASK_CHECK(t->orderLen < 63);
	t->order[t->orderLen++] = 'd';
}

static unsigned char* readFont(int* outSize)
{
	FILE* fp = fopen(FONT_PATH, "rb");
	unsigned char* data;
	int size, readed;
	TASK_CHECK(fp != NULL);
	fseek(fp, 0, SEEK_END);
	size = (int)ftell(fp);
	fseek(fp, 0, SEEK_SET);
	TASK_CHECK(size > 0);
	data = (unsigned char*)malloc((size_t)size);
	TASK_CHECK(data != NULL);
	readed = (int)fread(data, 1, (size_t)size, fp);
	fclose(fp);
	TASK_CHECK(readed == size);
	*outSize = size;
	return data;
}

static FONScontext* makeChecked(Trace* t)
{
	FONSparams p;
	memset(&p, 0, sizeof(p));
	p.width = p.height = 128;
	p.flags = FONS_ZERO_TOPLEFT;
	p.userPtr = t;
	p.renderDraw = traceDraw;
	{
		FONScontext* s = fonsCreateInternal(&p);
		int fontSize;
		unsigned char* data = readFont(&fontSize);
		int id;
		TASK_CHECK(s != NULL);
		id = fonsAddFontMem(s, "local", data, fontSize, 1);
		TASK_CHECK(id != FONS_INVALID);
		fonsSetFont(s, id);
		fonsSetSize(s, 20.0f);
		fonsSetUploadCallback(s, checkedUpdate);
		return s;
	}
}

static FONScontext* makeSync(Trace* t)
{
	FONSparams p;
	memset(&p, 0, sizeof(p));
	p.width = p.height = 128;
	p.flags = FONS_ZERO_TOPLEFT;
	p.userPtr = t;
	p.renderUpdate = syncUpdate;
	p.renderDraw = traceDraw;
	{
		FONScontext* s = fonsCreateInternal(&p);
		int fontSize;
		unsigned char* data = readFont(&fontSize);
		int id;
		TASK_CHECK(s != NULL);
		id = fonsAddFontMem(s, "local", data, fontSize, 1);
		TASK_CHECK(id != FONS_INVALID);
		fonsSetFont(s, id);
		fonsSetSize(s, 20.0f);
		return s;
	}
}

static int isUtf8Boundary(const char* p)
{
	return (((unsigned char)*p) & 0xC0) != 0x80;
}

// First upload is refused, then retried; everything that depends on the dirty
// region stays retained and atlas management reports busy in the meantime.
static void testFailureRetryAndBusyOps(void)
{
	Trace t;
	Trace ref;
	FONScontext* s;
	FONScontext* rs;
	const char* text = "AB";
	FONSdrawProgress r;
	int dirty[4];
	int w, h;
	int updatesBeforeRetry;
	float syncWidth, syncPen;

	memset(&t, 0, sizeof(t));
	memset(&ref, 0, sizeof(ref));
	t.accept = 0;

	s = makeChecked(&t);
	rs = makeSync(&ref);

	syncWidth = fonsTextBounds(rs, 0.0f, 20.0f, text, NULL, NULL);
	syncPen = fonsDrawText(rs, 0.0f, 20.0f, text, NULL);
	TASK_CHECK(ref.updates == 1 && ref.draws == 1);
	TASK_CHECK(ref.order[0] == 'u' && ref.order[1] == 'd');

	// Initial submission is refused: glyphs were generated, nothing drawn.
	r = fonsDrawTextAsync(s, 0.0f, 20.0f, text, NULL);
	TASK_CHECK(r.next == text + 2);
	TASK_CHECK(r.blocked == 1);
	TASK_CHECK(t.updates >= 1);
	TASK_CHECK(t.draws == 0);
	TASK_CHECK(fabsf(r.x - syncPen) < 0.0001f);
	// So far only the single refused upload has happened.
	TASK_CHECK(t.orderLen == 1 && t.order[0] == 'u');

	// The dirty query must not act as an upload confirmation.
	TASK_CHECK(fonsValidateTexture(s, dirty) == 0);
	TASK_CHECK(t.updates == 1);

	// Atlas resize/reset stay busy and preserve the current atlas.
	TASK_CHECK(fonsExpandAtlas(s, 256, 256) == 0);
	fonsGetAtlasSize(s, &w, &h);
	TASK_CHECK(w == 128 && h == 128);
	TASK_CHECK(fonsResetAtlas(s, 128, 128) == 0);
	fonsGetAtlasSize(s, &w, &h);
	TASK_CHECK(w == 128 && h == 128);

	// Debug drawing must not touch or clear the blocked batch.
	fonsDrawDebug(s, 0.0f, 0.0f);
	TASK_CHECK(t.draws == 0);

	// Measuring still works and may cache new glyphs in free atlas slots; it
	// must not reallocate or rewrite the texture the pending vertices use.
	{
		int rw, rh, tw, th;
		int texW, texH;
		const unsigned char* tex;
		unsigned char* snapshot;
		float measured = fonsTextBounds(s, 0.0f, 20.0f, "AB", NULL, NULL);
		float more;
		TASK_CHECK(fabsf(measured - syncWidth) < 0.0001f);

		// Snapshot the pixels of the retained dirty region before caching more.
		tex = fonsGetTextureData(s, &texW, &texH);
		rw = t.rects[0][2] - t.rects[0][0];
		rh = t.rects[0][3] - t.rects[0][1];
		snapshot = (unsigned char*)malloc((size_t)(rw * rh));
		TASK_CHECK(snapshot != NULL);
		for (th = 0; th < rh; th++) {
			for (tw = 0; tw < rw; tw++) {
				snapshot[th * rw + tw] =
					tex[(t.rects[0][1] + th) * texW + t.rects[0][0] + tw];
			}
		}

		more = fonsTextBounds(s, 0.0f, 20.0f, "QW", NULL, NULL);
		TASK_CHECK(more > 0.0f);

		// The texture backing the blocked batch is byte-for-byte unchanged.
		tex = fonsGetTextureData(s, &texW, &texH);
		for (th = 0; th < rh; th++) {
			for (tw = 0; tw < rw; tw++) {
				TASK_CHECK(tex[(t.rects[0][1] + th) * texW + t.rects[0][0] + tw]
				           == snapshot[th * rw + tw]);
			}
		}
		free(snapshot);
	}
	TASK_CHECK(t.draws == 0);

	// Retry succeeds: exactly one more upload, then one draw, original rect
	// retained (the measured glyphs can only grow the region).
	updatesBeforeRetry = t.updates;
	t.accept = 1;
	TASK_CHECK(fonsRetryUpload(s) == 1);
	TASK_CHECK(t.updates == updatesBeforeRetry + 1);
	TASK_CHECK(t.draws == 1);
	TASK_CHECK(t.nrects >= 2);
	TASK_CHECK(t.rects[t.nrects - 1][0] <= t.rects[0][0]);
	TASK_CHECK(t.rects[t.nrects - 1][1] <= t.rects[0][1]);
	TASK_CHECK(t.rects[t.nrects - 1][2] >= t.rects[0][2]);
	TASK_CHECK(t.rects[t.nrects - 1][3] >= t.rects[0][3]);

	// Nothing pending: further retries are no-ops and the draw is not repeated.
	TASK_CHECK(fonsRetryUpload(s) == 1);
	TASK_CHECK(t.updates == updatesBeforeRetry + 1);
	TASK_CHECK(t.draws == 1);

	// The whole input was already batched: the first continue finishes it at
	// the end of the input, then the active state is released.
	r = fonsContinueTextAsync(s);
	TASK_CHECK(r.next == text + 2);
	TASK_CHECK(r.blocked == 0);
	{
		FONSdrawProgress empty = fonsContinueTextAsync(s);
		TASK_CHECK(empty.next == NULL && empty.blocked == 0);
	}

	// The synchronous entry point still works on top of the checked backend.
	{
		float pen = fonsDrawText(s, 0.0f, 60.0f, "CD", NULL);
		TASK_CHECK(pen > 0.0f);
		TASK_CHECK(t.draws == 2);
	}
	// Full recorded order: refused upload, accepted upload + draw, then the
	// synchronous draw's accepted upload + draw.
	TASK_CHECK(t.orderLen == 5);
	TASK_CHECK(memcmp(t.order, "uudud", 5) == 0);

	fonsDeleteInternal(s);
	fonsDeleteInternal(rs);
}

// Drives the active draw to completion through the continuation API and
// compares every emitted vertex and UV against the synchronous reference.
static FONSdrawProgress driveToEnd(FONScontext* s, Trace* actual,
                                   Trace* reference, const char* text)
{
	FONSdrawProgress r;
	int guard = 0;
	int i;
	size_t len = strlen(text);

	r = fonsContinueTextAsync(s);
	while (r.next < text + len && guard++ < 32) {
		TASK_CHECK(isUtf8Boundary(r.next));
		r = fonsContinueTextAsync(s);
	}
	TASK_CHECK(r.next == text + len);
	TASK_CHECK(r.blocked == 0);
	// Once finished the active state is released; another continue has none.
	{
		FONSdrawProgress empty = fonsContinueTextAsync(s);
		TASK_CHECK(empty.next == NULL && empty.blocked == 0);
	}

	// Several batches must actually have been committed, none over capacity.
	TASK_CHECK(actual->nvertCounts >= 2);
	{
		int total = 0;
		for (i = 0; i < actual->nvertCounts; i++) {
			TASK_CHECK(actual->vertCounts[i] <= FONS_VERTEX_COUNT);
			total += actual->vertCounts[i];
		}
		TASK_CHECK(total == reference->floats / 2);
	}

	// Same geometry and UVs as the synchronous layout, in the same order.
	TASK_CHECK(actual->floats == reference->floats);
	TASK_CHECK(actual->uvfloats == reference->uvfloats);
	for (i = 0; i < actual->floats; i++)
		TASK_CHECK(fabsf(actual->positions[i] - reference->positions[i]) < 0.0001f);
	for (i = 0; i < actual->uvfloats; i++)
		TASK_CHECK(fabsf(actual->uvs[i] - reference->uvs[i]) < 0.0001f);

	// Callback ordering: it starts with the single refused upload. A later
	// batch may draw without a new upload when all its glyphs are already
	// cached, so the key invariant is that no draw happens before the accepted
	// retry, and every draw matches one submitted vertex batch.
	{
		int k, firstDraw = -1, drawsSeen = 0;
		TASK_CHECK(actual->orderLen >= 2);
		TASK_CHECK(actual->order[0] == 'u');
		TASK_CHECK(actual->order[1] == 'u');
		for (k = 0; k < actual->orderLen; k++) {
			TASK_CHECK(actual->order[k] == 'u' || actual->order[k] == 'd');
			if (actual->order[k] == 'd') {
				if (firstDraw < 0)
					firstDraw = k;
				drawsSeen++;
			}
		}
		TASK_CHECK(firstDraw >= 2);
		TASK_CHECK(drawsSeen == actual->draws);
		TASK_CHECK(drawsSeen == actual->nvertCounts);
	}
	return r;
}

// Starts an asynchronous draw behind a refused first upload, retries it, then
// drives the draw to completion against the synchronous reference.
static void runContinuation(FONScontext* s, FONScontext* rs, Trace* actual,
                            Trace* reference, float x, float y,
                            const char* text)
{
	FONSdrawProgress r;
	float refPen;

	actual->accept = 0;

	r = fonsDrawTextAsync(s, x, y, text, NULL);
	TASK_CHECK(r.blocked == 1);
	TASK_CHECK(actual->draws == 0);

	actual->accept = 1;
	TASK_CHECK(fonsRetryUpload(s) == 1);

	r = driveToEnd(s, actual, reference, text);

	// Final pen matches the synchronous return value.
	refPen = fonsDrawText(rs, x, y, text, NULL);
	TASK_CHECK(fabsf(r.x - refPen) < 0.0001f);
}

// Full vertex batches pause at the first uncommitted UTF-8 character; the
// continuation keeps kerning and alignment across the pause points.
static void testFullBatchContinuation(void)
{
	// 4th glyph is the two-byte e-acute; the first batch holds three glyphs.
	const char* text = "abc\xc3\xa9\xe2\x80\x94na\xc3\xafveAVAVAVAV";
	Trace centerTrace, centerRef, rightTrace, rightRef;
	FONScontext *cs, *crs, *rs2, *rrs2;
	FONSdrawProgress r;
	float refPen;

	TASK_CHECK(strlen(text) > 16);

	memset(&centerTrace, 0, sizeof(centerTrace));
	memset(&centerRef, 0, sizeof(centerRef));
	memset(&rightTrace, 0, sizeof(rightTrace));
	memset(&rightRef, 0, sizeof(rightRef));

	// Center alignment, with the first batch refused and retried.
	cs = makeChecked(&centerTrace);
	crs = makeSync(&centerRef);
	fonsSetAlign(cs, FONS_ALIGN_CENTER | FONS_ALIGN_BASELINE);
	fonsSetAlign(crs, FONS_ALIGN_CENTER | FONS_ALIGN_BASELINE);
	fonsDrawText(crs, 50.0f, 20.0f, text, NULL);
	runContinuation(cs, crs, &centerTrace, &centerRef, 50.0f, 20.0f, text);
	fonsDeleteInternal(cs);
	fonsDeleteInternal(crs);

	// Right alignment. Refuse the first upload so the full-batch pause is
	// visible, then inspect its byte and pen position before continuing the
	// same active context.
	rs2 = makeChecked(&rightTrace);
	rrs2 = makeSync(&rightRef);
	fonsSetAlign(rs2, FONS_ALIGN_RIGHT | FONS_ALIGN_BASELINE);
	fonsSetAlign(rrs2, FONS_ALIGN_RIGHT | FONS_ALIGN_BASELINE);
	fonsDrawText(rrs2, 90.0f, 20.0f, text, NULL);

	rightTrace.accept = 0;
	r = fonsDrawTextAsync(rs2, 90.0f, 20.0f, text, NULL);
	TASK_CHECK(r.blocked == 1);
	TASK_CHECK(rightTrace.draws == 0);
	TASK_CHECK(r.next == text + 3);
	TASK_CHECK(isUtf8Boundary(r.next));
	TASK_CHECK(((unsigned char)r.next[0]) == 0xc3);
	// Right alignment shifts the origin left by the full text width; the pen at
	// the pause must be origin plus the advance of the committed prefix.
	{
		float totalAdvance = fonsTextBounds(rs2, 0.0f, 20.0f, text, NULL, NULL);
		float prefixAdvance = fonsTextBounds(rs2, 0.0f, 20.0f, "abc", NULL, NULL);
		float expectedPen = 90.0f - totalAdvance + prefixAdvance;
		TASK_CHECK(fabsf(r.x - expectedPen) < 0.0001f);
	}

	rightTrace.accept = 1;
	TASK_CHECK(fonsRetryUpload(rs2) == 1);
	r = driveToEnd(rs2, &rightTrace, &rightRef, text);
	refPen = fonsDrawText(rrs2, 90.0f, 20.0f, text, NULL);
	TASK_CHECK(fabsf(r.x - refPen) < 0.0001f);
	fonsDeleteInternal(rs2);
	fonsDeleteInternal(rrs2);
}

// When the whole string fits in the last batch and the frame-end upload is
// refused, progress still reaches the end of the input while staying blocked.
static void testFrameEndRefusal(void)
{
	Trace t;
	FONScontext* s;
	const char* text = "Hi";
	FONSdrawProgress r;

	memset(&t, 0, sizeof(t));
	t.accept = 0;
	s = makeChecked(&t);

	r = fonsDrawTextAsync(s, 0.0f, 20.0f, text, NULL);
	TASK_CHECK(r.next == text + 2);
	TASK_CHECK(r.blocked == 1);
	TASK_CHECK(t.draws == 0);

	t.accept = 1;
	TASK_CHECK(fonsRetryUpload(s) == 1);
	TASK_CHECK(t.draws == 1);

	// The text was already fully batched, so the first continue completes with
	// progress still pointing at the end of the input.
	r = fonsContinueTextAsync(s);
	TASK_CHECK(r.next == text + 2);
	TASK_CHECK(r.blocked == 0);
	{
		FONSdrawProgress empty = fonsContinueTextAsync(s);
		TASK_CHECK(empty.next == NULL && empty.blocked == 0);
	}
	fonsDeleteInternal(s);
}

// A new begin while a draw is active reports busy instead of replacing it.
static void testBusyBegin(void)
{
	Trace t;
	FONScontext* s;
	const char* first = "AB";
	const char* second = "CD";
	FONSdrawProgress r;

	memset(&t, 0, sizeof(t));
	t.accept = 0;
	s = makeChecked(&t);

	r = fonsDrawTextAsync(s, 0.0f, 20.0f, first, NULL);
	TASK_CHECK(r.blocked == 1);

	// The second request must not clobber the active continuation state.
	r = fonsDrawTextAsync(s, 40.0f, 20.0f, second, NULL);
	TASK_CHECK(r.blocked == 1);
	TASK_CHECK(r.next >= first && r.next <= first + 2);

	t.accept = 1;
	TASK_CHECK(fonsRetryUpload(s) == 1);
	r = fonsContinueTextAsync(s);
	TASK_CHECK(r.next == first + 2 && r.blocked == 0);
	{
		FONSdrawProgress empty = fonsContinueTextAsync(s);
		TASK_CHECK(empty.next == NULL && empty.blocked == 0);
	}

	// Once drained, a fresh draw starts from the new string.
	r = fonsDrawTextAsync(s, 40.0f, 20.0f, second, NULL);
	TASK_CHECK(r.next == second + 2);
	TASK_CHECK(r.blocked == 0);
	fonsDeleteInternal(s);
}

int main(void)
{
	testFailureRetryAndBusyOps();
	testFullBatchContinuation();
	testFrameEndRefusal();
	testBusyBegin();
	puts("FONTSTASH_ASYNC_REGRESSION ok");
	return 0;
}
