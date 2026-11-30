// Regression tests for the checked (asynchronous) fontstash upload backend.
// Compiled by task_support/check.sh with main renamed to task_user_main and
// task_support/check.h force-included for TASK_CHECK.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define FONS_VERTEX_COUNT 18
#define FONTSTASH_IMPLEMENTATION
#include "fontstash.h"

#define TRACE_DRAWS 64
#define TRACE_FLOATS 8192

typedef struct {
	int accept;
	int updates;
	int draws;
	int updateRects[TRACE_DRAWS][4];
	int drawVerts[TRACE_DRAWS];
	float pos[TRACE_FLOATS];
	float uv[TRACE_FLOATS];
	int nfloats;
} Trace;

static int trace_update(void* p, int* rect, const unsigned char* data)
{
	Trace* t = (Trace*)p;
	TASK_CHECK(rect != NULL);
	TASK_CHECK(data != NULL);
	TASK_CHECK(rect[0] < rect[2] && rect[1] < rect[3]);
	TASK_CHECK(t->updates < TRACE_DRAWS);
	memcpy(t->updateRects[t->updates], rect, sizeof(int) * 4);
	t->updates++;
	return t->accept;
}

static void trace_draw(void* p, const float* verts, const float* tcoords,
                       const unsigned int* colors, int nverts)
{
	Trace* t = (Trace*)p;
	int i;
	TASK_CHECK(verts != NULL);
	TASK_CHECK(tcoords != NULL);
	TASK_CHECK(colors != NULL);
	TASK_CHECK(nverts > 0);
	TASK_CHECK(t->draws < TRACE_DRAWS);
	TASK_CHECK(t->nfloats + nverts * 2 <= TRACE_FLOATS);
	t->drawVerts[t->draws] = nverts;
	for (i = 0; i < nverts * 2; i++) {
		t->pos[t->nfloats] = verts[i];
		t->uv[t->nfloats] = tcoords[i];
		t->nfloats++;
	}
	t->draws++;
}

static void legacy_update(void* p, int* rect, const unsigned char* data)
{
	Trace* t = (Trace*)p;
	TASK_CHECK(rect != NULL && data != NULL);
	t->updates++;
}

static unsigned char* read_file(const char* path, int* out_size)
{
	FILE* fp = fopen(path, "rb");
	long len;
	unsigned char* buf;
	if (fp == NULL)
		return NULL;
	fseek(fp, 0, SEEK_END);
	len = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	if (len <= 0) {
		fclose(fp);
		return NULL;
	}
	buf = (unsigned char*)malloc((size_t)len);
	if (buf == NULL) {
		fclose(fp);
		return NULL;
	}
	if (fread(buf, 1, (size_t)len, fp) != (size_t)len) {
		free(buf);
		fclose(fp);
		return NULL;
	}
	fclose(fp);
	*out_size = (int)len;
	return buf;
}

static FONScontext* make_ctx(Trace* t, int w, int h)
{
	FONSparams p;
	memset(&p, 0, sizeof(p));
	p.width = w;
	p.height = h;
	p.flags = FONS_ZERO_TOPLEFT;
	p.userPtr = t;
	p.renderDraw = trace_draw;
	return fonsCreateInternal(&p);
}

// Creates a context and loads one in-memory font (freeData=0 so the caller
// keeps ownership). The single font always gets id 0 in a fresh context.
static FONScontext* make_loaded_ctx(Trace* t, int w, int h,
                                    const unsigned char* data, int size)
{
	FONScontext* s = make_ctx(t, w, h);
	int id;
	if (s == NULL)
		return NULL;
	id = fonsAddFontMem(s, "font", (unsigned char*)data, size, 0);
	TASK_CHECK(id == 0);
	return s;
}

static int same_rect(const int a[4], const int b[4])
{
	return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

// First upload is refused, then accepted: the dirty region and the batch are
// retained, atlas operations report busy, queries never confirm the upload.
static void test_retry_and_busy(const unsigned char* data, int size)
{
	Trace t;
	FONScontext* s;
	FONSdrawProgress r, r2;
	int dirty1[4], dirty2[4];
	int w, h;

	memset(&t, 0, sizeof(t));
	t.accept = 0;
	s = make_loaded_ctx(&t, 256, 256, data, size);
	TASK_CHECK(s != NULL);
	fonsSetFont(s, 0);
	fonsSetSize(s, 20);
	fonsSetUploadCallback(s, trace_update);

	r = fonsDrawTextAsync(s, 0, 20, "AB", NULL);
	TASK_CHECK(r.blocked == 1);
	TASK_CHECK(r.next != NULL);
	TASK_CHECK(strcmp(r.next, "") == 0); // progressed to the terminating end
	TASK_CHECK(t.updates == 1);
	TASK_CHECK(t.draws == 0);

	// A new begin while a submission is active must report busy, not replace it.
	r2 = fonsDrawTextAsync(s, 0, 20, "ZZ", NULL);
	TASK_CHECK(r2.blocked == 1);
	TASK_CHECK(r2.next == r.next);

	// Dirty-region queries are not upload confirmations: the region survives.
	TASK_CHECK(fonsValidateTexture(s, dirty1) == 1);
	TASK_CHECK(fonsValidateTexture(s, dirty2) == 1);
	TASK_CHECK(same_rect(dirty1, dirty2));

	// Atlas resize/reset stay busy and preserve the current atlas.
	TASK_CHECK(fonsExpandAtlas(s, 512, 512) == 0);
	fonsGetAtlasSize(s, &w, &h);
	TASK_CHECK(w == 256 && h == 256);
	TASK_CHECK(fonsResetAtlas(s, 512, 512) == 0);
	fonsGetAtlasSize(s, &w, &h);
	TASK_CHECK(w == 256 && h == 256);

	// Debug drawing must not flush or sample the unconfirmed texture.
	fonsDrawDebug(s, 0, 0);
	TASK_CHECK(t.draws == 0);

	// Retry while the backend still refuses: still blocked, update re-attempted.
	TASK_CHECK(fonsRetryUpload(s) == 0);
	TASK_CHECK(t.updates == 2);
	TASK_CHECK(t.draws == 0);
	TASK_CHECK(same_rect(t.updateRects[0], t.updateRects[1]));

	// Once accepted, the batch is drawn exactly once, with the same region.
	t.accept = 1;
	TASK_CHECK(fonsRetryUpload(s) == 1);
	TASK_CHECK(t.updates == 3);
	TASK_CHECK(same_rect(t.updateRects[1], t.updateRects[2]));
	TASK_CHECK(t.draws == 1);
	TASK_CHECK(t.drawVerts[0] == 12);

	// No pending work remains: further retries do not redraw the old batch.
	TASK_CHECK(fonsRetryUpload(s) == 1);
	TASK_CHECK(t.draws == 1);

	// The continuation state was released; a fresh submission runs to completion.
	r = fonsDrawTextAsync(s, 0, 20, "C", NULL);
	TASK_CHECK(r.blocked == 0);
	TASK_CHECK(strcmp(r.next, "") == 0);
	TASK_CHECK(t.draws == 2);

	fonsDeleteInternal(s);
}

// While blocked, measurement still works, glyphs may fill free atlas slots,
// and the texture region referenced by the retained vertices is untouched.
static void test_measure_while_blocked(const unsigned char* data, int size)
{
	Trace t;
	FONScontext* s;
	FONSdrawProgress r;
	int dirty[4];
	int rw, rh, i;
	const unsigned char* tex;
	unsigned char* snapshot;
	float width_blocked, width_after;

	memset(&t, 0, sizeof(t));
	t.accept = 0;
	s = make_loaded_ctx(&t, 256, 256, data, size);
	TASK_CHECK(s != NULL);
	fonsSetFont(s, 0);
	fonsSetSize(s, 20);
	fonsSetUploadCallback(s, trace_update);

	r = fonsDrawTextAsync(s, 0, 20, "A", NULL);
	TASK_CHECK(r.blocked == 1);
	TASK_CHECK(t.draws == 0);

	TASK_CHECK(fonsValidateTexture(s, dirty) == 1);
	tex = fonsGetTextureData(s, NULL, NULL);
	TASK_CHECK(tex != NULL);
	rw = dirty[2] - dirty[0];
	rh = dirty[3] - dirty[1];
	snapshot = (unsigned char*)malloc((size_t)(rw * rh));
	TASK_CHECK(snapshot != NULL);
	for (i = 0; i < rh; i++) {
		memcpy(snapshot + i * rw,
		       tex + (dirty[1] + i) * 256 + dirty[0],
		       (size_t)rw);
	}

	// Measuring other glyphs rasterizes into free slots without touching the
	// region whose upload is still pending.
	width_blocked = fonsTextBounds(s, 0, 20, "BCDE", NULL, NULL);
	TASK_CHECK(width_blocked > 0.0f);
	for (i = 0; i < rh; i++) {
		TASK_CHECK(memcmp(snapshot + i * rw,
		                  tex + (dirty[1] + i) * 256 + dirty[0],
		                  (size_t)rw) == 0);
	}
	// The pending dirty region is still reported (not cleared by the query);
	// caching new glyphs may grow it, but the original region stays covered.
	{
		int dirty_again[4];
		TASK_CHECK(fonsValidateTexture(s, dirty_again) == 1);
		TASK_CHECK(dirty_again[0] <= dirty[0] && dirty_again[1] <= dirty[1] &&
		           dirty_again[2] >= dirty[2] && dirty_again[3] >= dirty[3]);
		TASK_CHECK(fonsValidateTexture(s, dirty_again) == 1);
	}

	t.accept = 1;
	TASK_CHECK(fonsRetryUpload(s) == 1);
	TASK_CHECK(t.draws == 1);
	// The accepted upload still covers the region that was deferred first.
	TASK_CHECK(t.updateRects[1][0] <= t.updateRects[0][0] &&
	           t.updateRects[1][1] <= t.updateRects[0][1] &&
	           t.updateRects[1][2] >= t.updateRects[0][2] &&
	           t.updateRects[1][3] >= t.updateRects[0][3]);
	width_after = fonsTextBounds(s, 0, 20, "BCDE", NULL, NULL);
	TASK_CHECK(fabsf(width_after - width_blocked) < 0.0001f);

	free(snapshot);
	fonsDeleteInternal(s);
}

// A full vertex batch pauses at the first uncommitted UTF-8 codepoint; the
// returned byte and pen positions let the caller finish the same string with
// kerning and center alignment intact. Uses multibyte (Japanese) characters.
static void test_full_batch_continuation(const unsigned char* jp, int jp_size)
{
	static const char* text = "AあいうえおかきくけこAあいうえおかきくけこAあ";
	Trace actual, ref;
	FONScontext* s;
	FONScontext* rs;
	FONSdrawProgress r;
	size_t len;
	float total_width, sub_width;
	float expected_x;
	int i, guard;

	memset(&actual, 0, sizeof(actual));
	actual.accept = 0;
	s = make_loaded_ctx(&actual, 256, 256, jp, jp_size);
	TASK_CHECK(s != NULL);
	fonsSetFont(s, 0);
	fonsSetSize(s, 20);
	fonsSetAlign(s, FONS_ALIGN_CENTER | FONS_ALIGN_BASELINE);
	fonsSetUploadCallback(s, trace_update);

	len = strlen(text);
	r = fonsDrawTextAsync(s, 50, 20, text, NULL);
	// The batch filled (3 glyphs per 18-vertex batch) and the upload was refused.
	TASK_CHECK(r.blocked == 1);
	TASK_CHECK(r.next > text);
	TASK_CHECK(r.next < text + len);
	// The pause sits on a UTF-8 lead byte, never in the middle of a character.
	TASK_CHECK((unsigned char)r.next[0] < 0x80 || (unsigned char)r.next[0] >= 0xC0);
	TASK_CHECK(actual.draws == 0);
	TASK_CHECK(actual.updates == 1);

	// Continuing before the upload is accepted stays at the same position.
	{
		FONSdrawProgress stuck = fonsContinueTextAsync(s);
		TASK_CHECK(stuck.blocked == 1);
		TASK_CHECK(stuck.next == r.next);
		TASK_CHECK(actual.updates == 1);
	}

	// Synchronous reference layout with the identical alignment and font.
	memset(&ref, 0, sizeof(ref));
	ref.accept = 1;
	rs = make_loaded_ctx(&ref, 256, 256, jp, jp_size);
	TASK_CHECK(rs != NULL);
	fonsSetFont(rs, 0);
	fonsSetSize(rs, 20);
	fonsSetAlign(rs, FONS_ALIGN_CENTER | FONS_ALIGN_BASELINE);
	TASK_CHECK(fonsDrawText(rs, 50, 20, text, NULL) > 0.0f);

	// The reported pen must match the reference pen at that byte boundary,
	// which also exercises the center-alignment origin.
	total_width = fonsTextBounds(rs, 50, 20, text, NULL, NULL);
	sub_width = fonsTextBounds(rs, 50, 20, text, r.next, NULL);
	expected_x = 50.0f - total_width * 0.5f + sub_width;
	TASK_CHECK(fabsf(r.x - expected_x) < 0.001f);

	// Accept the upload, submit the retained batch, then drive the continuation
	// over the rest of the original string.
	actual.accept = 1;
	TASK_CHECK(fonsRetryUpload(s) == 1);
	TASK_CHECK(actual.draws == 1);
	guard = 0;
	while (r.next < text + len && guard < 100) {
		r = fonsContinueTextAsync(s);
		guard++;
	}
	TASK_CHECK(guard < 100);
	TASK_CHECK(r.next == text + len);
	TASK_CHECK(r.blocked == 0);

	// Same number of batches, vertices, positions and UVs as the sync run.
	TASK_CHECK(actual.draws == ref.draws);
	TASK_CHECK(actual.nfloats == ref.nfloats);
	for (i = 0; i < actual.nfloats; i++) {
		TASK_CHECK(fabsf(actual.pos[i] - ref.pos[i]) < 0.0001f);
		TASK_CHECK(fabsf(actual.uv[i] - ref.uv[i]) < 0.0001f);
	}
	// Every batch kept its 6-vertices-per-glyph ordering.
	for (i = 0; i < actual.draws; i++)
		TASK_CHECK(actual.drawVerts[i] > 0 && actual.drawVerts[i] % 6 == 0);
	// Retrying again must not redraw already submitted batches.
	{
		int draws_before = actual.draws;
		TASK_CHECK(fonsRetryUpload(s) == 1);
		TASK_CHECK(actual.draws == draws_before);
	}

	fonsDeleteInternal(s);
	fonsDeleteInternal(rs);
}

// The legacy synchronous path keeps its void callback, return value and
// validate-clears-dirty behavior.
static void test_legacy_sync(const unsigned char* data, int size)
{
	Trace t;
	FONSparams p;
	FONScontext* s;
	int dirty[4];
	float advance;
	int id;

	memset(&t, 0, sizeof(t));
	memset(&p, 0, sizeof(p));
	p.width = p.height = 256;
	p.flags = FONS_ZERO_TOPLEFT;
	p.userPtr = &t;
	p.renderUpdate = legacy_update;
	p.renderDraw = trace_draw;
	s = fonsCreateInternal(&p);
	TASK_CHECK(s != NULL);
	id = fonsAddFontMem(s, "font", (unsigned char*)data, size, 0);
	TASK_CHECK(id == 0);
	fonsSetFont(s, 0);
	fonsSetSize(s, 20);

	advance = fonsDrawText(s, 0, 20, "AB", NULL);
	TASK_CHECK(advance > 0.0f);
	TASK_CHECK(t.updates == 1);
	TASK_CHECK(t.draws == 1);
	TASK_CHECK(t.drawVerts[0] == 12);
	// The synchronous flush cleared the dirty region itself.
	TASK_CHECK(fonsValidateTexture(s, dirty) == 0);

	fonsDeleteInternal(s);
}

int main(void)
{
	int serif_size, jp_size;
	unsigned char* serif_data;
	unsigned char* jp_data;

	serif_data = read_file("example/DroidSerif-Regular.ttf", &serif_size);
	TASK_CHECK(serif_data != NULL);
	jp_data = read_file("example/DroidSansJapanese.ttf", &jp_size);
	TASK_CHECK(jp_data != NULL);

	test_legacy_sync(serif_data, serif_size);
	test_retry_and_busy(serif_data, serif_size);
	test_measure_while_blocked(serif_data, serif_size);
	test_full_batch_continuation(jp_data, jp_size);

	free(serif_data);
	free(jp_data);
	return 0;
}
