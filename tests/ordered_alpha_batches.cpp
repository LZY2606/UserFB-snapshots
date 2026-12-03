/*
	ordered_alpha_batches.cpp - regression cases for the ordered alpha batching
	mode in spritebatch_alpha_order.cpp.

	A recording backend stands in for the GPU: it hands out (optionally scripted,
	non-monotonic) texture handles, keeps the pixels of every generated texture,
	and records the exact order of batches delivered to the submit callback. The
	callback also rasterizes each sprite into a small RGBA framebuffer with
	source-over blending; every case compares that buffer against a reference
	rendered in the original submission order, so any illegal reorder of
	overlapping translucent sprites shows up as a pixel mismatch.
*/

#include "task_review/check.h"
#include "cute_spritebatch.h"
#include "spritebatch_alpha_order.h"

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <utility>
#include <vector>

namespace {

const int FB_ORIGIN = -64; // device pixel covered by fb texel (0,0)
const int FB_SIZE = 160;

uint32_t make_rgba(unsigned r, unsigned g, unsigned b, unsigned a)
{
	return r | (g << 8) | (b << 16) | (a << 24);
}

// Non-premultiplied source-over. Deterministic integer math: identical input
// sequences always produce identical output, so the reordered render and the
// reference render can be compared bit-exactly.
uint32_t blend_over(uint32_t dst, uint32_t src)
{
	unsigned sa = (src >> 24) & 0xff;
	if (!sa) return dst;
	if (sa == 255) return src;
	unsigned inv = 255 - sa;
	unsigned da = (dst >> 24) & 0xff;
	unsigned r = ((src & 0xff) * sa + (dst & 0xff) * inv) / 255;
	unsigned g = (((src >> 8) & 0xff) * sa + ((dst >> 8) & 0xff) * inv) / 255;
	unsigned b = (((src >> 16) & 0xff) * sa + ((dst >> 16) & 0xff) * inv) / 255;
	unsigned a = sa + (da * inv) / 255;
	return r | (g << 8) | (b << 16) | (a << 24);
}

// Maps a device pixel center into sprite-local texel space [0,w) x [0,h).
bool quad_local(const spritebatch_primitive_t& g, int w, int h, float px, float py, float* lx, float* ly)
{
	float dx = px - g.x, dy = py - g.y;
	float rx = g.c * dx + g.s * dy;  // inverse rotation
	float ry = -g.s * dx + g.c * dy;
	float fx = rx / g.sx + w * 0.5f; // handles mirrored (negative) scales
	float fy = ry / g.sy + h * 0.5f;
	if (fx >= 0.0f && fx < (float)w && fy >= 0.0f && fy < (float)h) {
		*lx = fx;
		*ly = fy;
		return true;
	}
	return false;
}

// Conservative half-open device-pixel coverage for a default quad, computed
// with the same transform the submit callback rasterizer uses.
spritebatch_alpha_rect_t coverage_of(float x, float y, float sx, float sy, float c, float s, int w, int h)
{
	float hw = w * 0.5f, hh = h * 0.5f;
	const float cx[4] = { -hw, hw, hw, -hw };
	const float cy[4] = { -hh, -hh, hh, hh };
	float mnx = 1e30f, mny = 1e30f, mxx = -1e30f, mxy = -1e30f;
	for (int i = 0; i < 4; ++i) {
		float lx = cx[i] * sx, ly = cy[i] * sy;
		float wx = c * lx - s * ly + x;
		float wy = s * lx + c * ly + y;
		if (wx < mnx) mnx = wx;
		if (wx > mxx) mxx = wx;
		if (wy < mny) mny = wy;
		if (wy > mxy) mxy = wy;
	}
	spritebatch_alpha_rect_t r;
	r.x0 = (int)floorf(mnx);
	r.y0 = (int)floorf(mny);
	r.x1 = (int)ceilf(mxx);
	r.y1 = (int)ceilf(mxy);
	return r;
}

spritebatch_sprite_t make_sprite(SPRITEBATCH_U64 id, int w, int h, float x, float y, float sx, float sy, float c, float s)
{
	spritebatch_sprite_t sp;
	memset(&sp, 0, sizeof(sp));
	sp.image_id = id;
	sp.w = w;
	sp.h = h;
	sp.geom.x = x;
	sp.geom.y = y;
	sp.geom.sx = sx;
	sp.geom.sy = sy;
	sp.geom.c = c;
	sp.geom.s = s;
	sp.minx = 0;
	sp.miny = 0;
	sp.maxx = 1;
	sp.maxy = 1;
	return sp;
}

struct Backend {
	struct Img { int w, h; uint32_t color; };
	struct Tex { int w, h; std::vector<uint32_t> px; };
	struct RecSprite {
		SPRITEBATCH_U64 image_id, texture_id;
		spritebatch_primitive_t geom;
		int w, h;
		float minx, miny, maxx, maxy;
	};
	struct RecBatch {
		SPRITEBATCH_U64 texture;
		int tex_w, tex_h;
		std::vector<RecSprite> sprites;
	};

	std::map<SPRITEBATCH_U64, Img> images;
	std::map<SPRITEBATCH_U64, Tex> textures;
	std::vector<SPRITEBATCH_U64> handle_script; // scripted (non-monotonic) handles
	std::vector<SPRITEBATCH_U64> created;       // handles in creation order
	std::vector<SPRITEBATCH_U64> destroyed;     // handles killed by defrag
	std::vector<RecBatch> batches;              // real callback order
	std::vector<uint32_t> fb;                   // small RGBA target
	SPRITEBATCH_U64 next_handle = 100;
	int missing_texture = 0;
};

void draw_sampled(Backend& b, const Backend::RecSprite& s)
{
	std::map<SPRITEBATCH_U64, Backend::Tex>::iterator it = b.textures.find(s.texture_id);
	if (it == b.textures.end()) {
		b.missing_texture = 1;
		return;
	}
	const Backend::Tex& t = it->second;
	for (int py = 0; py < FB_SIZE; ++py) {
		for (int px = 0; px < FB_SIZE; ++px) {
			float lx, ly;
			float wx = (float)(px + FB_ORIGIN) + 0.5f;
			float wy = (float)(py + FB_ORIGIN) + 0.5f;
			if (!quad_local(s.geom, s.w, s.h, wx, wy, &lx, &ly)) continue;
			float u = s.minx + (lx / (float)s.w) * (s.maxx - s.minx);
			float v = s.miny + (ly / (float)s.h) * (s.maxy - s.miny);
			int tx = (int)(u * t.w);
			int ty = (int)(v * t.h);
			if (tx < 0) tx = 0;
			if (tx >= t.w) tx = t.w - 1;
			if (ty < 0) ty = 0;
			if (ty >= t.h) ty = t.h - 1;
			uint32_t src = t.px[(size_t)ty * t.w + tx];
			size_t idx = (size_t)py * FB_SIZE + px;
			b.fb[idx] = blend_over(b.fb[idx], src);
		}
	}
}

void cb_get_pixels(SPRITEBATCH_U64 id, void* buffer, int bytes, void* udata)
{
	Backend& b = *(Backend*)udata;
	uint32_t color = b.images[id].color;
	uint32_t* p = (uint32_t*)buffer;
	for (int i = 0; i < bytes / 4; ++i) p[i] = color;
}

SPRITEBATCH_U64 cb_generate(void* pixels, int w, int h, void* udata)
{
	Backend& b = *(Backend*)udata;
	SPRITEBATCH_U64 handle;
	if (!b.handle_script.empty()) {
		handle = b.handle_script.front();
		b.handle_script.erase(b.handle_script.begin());
	} else {
		handle = b.next_handle++;
	}
	Backend::Tex t;
	t.w = w;
	t.h = h;
	t.px.assign((uint32_t*)pixels, (uint32_t*)pixels + (size_t)w * h);
	b.textures[handle] = std::move(t);
	b.created.push_back(handle);
	return handle;
}

void cb_destroy(SPRITEBATCH_U64 texture_id, void* udata)
{
	Backend& b = *(Backend*)udata;
	b.destroyed.push_back(texture_id);
	b.textures.erase(texture_id);
}

void cb_batch(spritebatch_sprite_t* sprites, int count, int w, int h, void* udata)
{
	Backend& b = *(Backend*)udata;
	Backend::RecBatch rb;
	rb.texture = sprites[0].texture_id;
	rb.tex_w = w;
	rb.tex_h = h;
	for (int i = 0; i < count; ++i) {
		Backend::RecSprite s;
		s.image_id = sprites[i].image_id;
		s.texture_id = sprites[i].texture_id;
		s.geom = sprites[i].geom;
		s.w = sprites[i].w;
		s.h = sprites[i].h;
		s.minx = sprites[i].minx;
		s.miny = sprites[i].miny;
		s.maxx = sprites[i].maxx;
		s.maxy = sprites[i].maxy;
		rb.sprites.push_back(s);
		draw_sampled(b, s);
	}
	b.batches.push_back(std::move(rb));
}

struct RefItem {
	spritebatch_primitive_t geom;
	int w, h;
	uint32_t color;
};

void draw_const(std::vector<uint32_t>& fb, const RefItem& it)
{
	for (int py = 0; py < FB_SIZE; ++py) {
		for (int px = 0; px < FB_SIZE; ++px) {
			float lx, ly;
			float wx = (float)(px + FB_ORIGIN) + 0.5f;
			float wy = (float)(py + FB_ORIGIN) + 0.5f;
			if (!quad_local(it.geom, it.w, it.h, wx, wy, &lx, &ly)) continue;
			size_t idx = (size_t)py * FB_SIZE + px;
			fb[idx] = blend_over(fb[idx], it.color);
		}
	}
}

struct Harness {
	Backend b;
	spritebatch_t sb;
	spritebatch_alpha_order_t* ao = 0;
	std::vector<RefItem> ref;
	std::vector<uint32_t> ref_fb;

	int init(sprites_sorter_fn* sorter = 0)
	{
		spritebatch_config_t c;
		spritebatch_set_default_config(&c);
		c.batch_callback = cb_batch;
		c.get_pixels_callback = cb_get_pixels;
		c.generate_texture_callback = cb_generate;
		c.delete_texture_callback = cb_destroy;
		c.sprites_sorter_callback = sorter;
		c.atlas_width_in_pixels = 64;
		c.atlas_height_in_pixels = 64;
		c.lonely_buffer_count_till_flush = 1; // defrag repacks eagerly
		c.pixel_stride = 4;
		if (spritebatch_init(&sb, &c, &b)) return 1;
		ao = spritebatch_alpha_order_create(&sb);
		b.fb.assign(FB_SIZE * FB_SIZE, 0);
		ref_fb.assign(FB_SIZE * FB_SIZE, 0);
		return 0;
	}

	void term()
	{
		spritebatch_alpha_order_destroy(ao);
		spritebatch_term(&sb);
	}

	void add_image(SPRITEBATCH_U64 id, int w, int h, uint32_t color)
	{
		Backend::Img img;
		img.w = w;
		img.h = h;
		img.color = color;
		b.images[id] = img;
	}

	void push(SPRITEBATCH_U64 id, float x, float y, float sx, float sy, float c, float s, int flags = 0)
	{
		const Backend::Img& im = b.images[id];
		spritebatch_sprite_t sp = make_sprite(id, im.w, im.h, x, y, sx, sy, c, s);
		push_rect(sp, coverage_of(x, y, sx, sy, c, s, im.w, im.h), flags);
	}

	void push_rect(const spritebatch_sprite_t& sp, spritebatch_alpha_rect_t r, int flags)
	{
		spritebatch_alpha_order_push(ao, sp, r, flags);
		// Everything except an explicit barrier command is drawn exactly once,
		// in submission order, in the reference render.
		RefItem it;
		it.geom = sp.geom;
		it.w = sp.w;
		it.h = sp.h;
		it.color = b.images[sp.image_id].color;
		ref.push_back(it);
	}

	void barrier()
	{
		spritebatch_alpha_order_barrier(ao);
	}

	int flush()
	{
		int n = spritebatch_alpha_order_flush(ao);
		for (size_t i = 0; i < ref.size(); ++i) draw_const(ref_fb, ref[i]);
		ref.clear();
		return n;
	}

	void reset_frame()
	{
		std::fill(b.fb.begin(), b.fb.end(), 0);
		std::fill(ref_fb.begin(), ref_fb.end(), 0);
		b.batches.clear();
	}

	void repack() // simulate atlas defrag/repacking between frames
	{
		spritebatch_tick(&sb);
		spritebatch_defrag(&sb);
	}

	bool fb_ok() const
	{
		return b.missing_texture == 0 && b.fb == ref_fb;
	}
};

void add_premade(Harness& h, SPRITEBATCH_U64 image_id, SPRITEBATCH_U64 texture_id, int tex_w, int tex_h)
{
	spritebatch_premade_sprite_t ps;
	ps.image_id = image_id;
	ps.w = h.b.images[image_id].w;
	ps.h = h.b.images[image_id].h;
	ps.minx = 0;
	ps.miny = 0;
	ps.maxx = 1;
	ps.maxy = 1;
	spritebatch_register_premade_atlas(&h.sb, texture_id, tex_w, tex_h, 1, &ps);
	Backend::Tex t;
	t.w = tex_w;
	t.h = tex_h;
	t.px.assign((size_t)tex_w * tex_h, h.b.images[image_id].color);
	h.b.textures[texture_id] = std::move(t);
}

bool has_handle(const std::vector<SPRITEBATCH_U64>& v, SPRITEBATCH_U64 h)
{
	return std::find(v.begin(), v.end(), h) != v.end();
}

// ---------------------------------------------------------------------------
// normal group
// ---------------------------------------------------------------------------

// Disjoint A, B, A where both A sprites resolve to the same flush-time atlas
// handle (different image ids) must collapse by one batch.
int case_aba_disjoint_merge()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));
	add_premade(h, 2, 777, 8, 8);

	// Warmup frame: get images 1 and 3 packed into an internal atlas.
	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(2, 8, 0, 1, 1, 1, 0);
	h.push(3, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	TASK_CHECK(h.b.created.size() == 3); // two lonely textures + one atlas
	SPRITEBATCH_U64 atlas = h.b.created.back();
	TASK_CHECK(h.b.destroyed.size() == 2); // repacking killed the lonely handles
	h.reset_frame();

	h.push(1, 2, 2, 1, 1, 1, 0);   // covers [0,4) x [0,4)
	h.push(2, 10, 2, 1, 1, 1, 0);  // covers [8,12) x [0,4)
	h.push(3, 18, 2, 1, 1, 1, 0);  // covers [16,20) x [0,4)
	int nb = h.flush();

	TASK_CHECK(nb == 2);
	TASK_CHECK(h.b.batches.size() == 2);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites.size() == 2);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[0].sprites[1].image_id == 3);
	TASK_CHECK(h.b.batches[1].texture == 777);
	TASK_CHECK(h.b.batches[1].sprites.size() == 1);
	TASK_CHECK(h.b.batches[1].sprites[0].image_id == 2);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// A, B, A where B overlaps both A sprites must keep the original order.
int case_overlap_order_preserved()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));
	add_premade(h, 2, 777, 8, 8);

	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(3, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	SPRITEBATCH_U64 atlas = h.b.created.back();
	h.reset_frame();

	h.push(1, 2, 2, 1, 1, 1, 0);  // [0,4)
	h.push(2, 4, 2, 1, 1, 1, 0);  // [2,6) overlaps both neighbors
	h.push(3, 5, 2, 1, 1, 1, 0);  // [3,7) overlaps img1 and img2
	int nb = h.flush();

	TASK_CHECK(nb == 3);
	TASK_CHECK(h.b.batches.size() == 3);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[1].texture == 777);
	TASK_CHECK(h.b.batches[1].sprites[0].image_id == 2);
	TASK_CHECK(h.b.batches[2].texture == atlas);
	TASK_CHECK(h.b.batches[2].sprites[0].image_id == 3);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// Rotated quads whose conservative coverage crosses must keep order; a
// disjoint rotated sprite with the same handle still merges.
int case_rotated_cross()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));
	add_premade(h, 3, 888, 8, 8);

	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(2, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	SPRITEBATCH_U64 atlas = h.b.created.back();
	h.reset_frame();

	const float c45 = 0.70710678f;
	h.push(1, 8, 8, 1, 1, c45, c45);    // rotated +45, coverage ~[5,11)
	h.push(3, 10, 10, 1, 1, c45, -c45); // rotated -45, coverage crosses img1
	h.push(2, 40, 40, 1, 1, c45, c45);  // far away, shares the atlas handle
	int nb = h.flush();

	TASK_CHECK(nb == 2);
	TASK_CHECK(h.b.batches.size() == 2);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites.size() == 2);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[0].sprites[1].image_id == 2);
	TASK_CHECK(h.b.batches[1].texture == 888);
	TASK_CHECK(h.b.batches[1].sprites.size() == 1);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// Mirrored (negative scale) and resized sprites: coverage must follow the
// mirrored extents, overlapping pairs keep order, disjoint ones merge.
int case_mirror_sizes()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 6, 6, make_rgba(30, 30, 220, 90));
	add_premade(h, 3, 999, 8, 8);

	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(2, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	SPRITEBATCH_U64 atlas = h.b.created.back();
	h.reset_frame();

	h.push(1, 0, 0, -2, 1, 1, 0);  // mirrored: covers x in [-4,4)
	h.push(3, 1, 1, 1, 1, 1, 0);   // 6x6 at (1,1): overlaps the mirrored quad
	h.push(2, 40, 0, 3, 1, 1, 0);  // 3x wide, disjoint at x in [34,46)
	int nb = h.flush();

	TASK_CHECK(nb == 2);
	TASK_CHECK(h.b.batches.size() == 2);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites.size() == 2);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[0].sprites[1].image_id == 2);
	TASK_CHECK(h.b.batches[1].texture == 999);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// ---------------------------------------------------------------------------
// boundary group
// ---------------------------------------------------------------------------

// Half-open rects that touch exactly do not overlap, so merging is allowed.
int case_touching_edges_merge()
{
	Harness h;
	TASK_CHECK(h.init() == 0);

	spritebatch_alpha_rect_t r = coverage_of(2, 2, 1, 1, 1, 0, 4, 4);
	TASK_CHECK(r.x0 == 0 && r.y0 == 0 && r.x1 == 4 && r.y1 == 4);

	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));
	add_premade(h, 2, 777, 8, 8);

	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(3, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	SPRITEBATCH_U64 atlas = h.b.created.back();
	h.reset_frame();

	h.push(1, 2, 2, 1, 1, 1, 0);   // [0,4)
	h.push(2, 6, 2, 1, 1, 1, 0);   // [4,8)  touches img1 exactly
	h.push(3, 10, 2, 1, 1, 1, 0);  // [8,12) touches img2 exactly
	int nb = h.flush();

	TASK_CHECK(nb == 2);
	TASK_CHECK(h.b.batches.size() == 2);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites.size() == 2);
	TASK_CHECK(h.b.batches[1].texture == 777);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// A single shared pixel of coverage is enough to preserve order.
int case_one_pixel_overlap_blocks()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));
	add_premade(h, 2, 777, 8, 8);

	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(3, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	SPRITEBATCH_U64 atlas = h.b.created.back();
	h.reset_frame();

	h.push(1, 2, 2, 1, 1, 1, 0);  // [0,4)
	h.push(2, 5, 2, 1, 1, 1, 0);  // [3,7)  overlaps img1 by one pixel
	h.push(3, 8, 2, 1, 1, 1, 0);  // [6,10) overlaps img2 by one pixel
	int nb = h.flush();

	TASK_CHECK(nb == 3);
	TASK_CHECK(h.b.batches.size() == 3);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[1].texture == 777);
	TASK_CHECK(h.b.batches[2].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[1].sprites[0].image_id == 2);
	TASK_CHECK(h.b.batches[2].sprites[0].image_id == 3);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// An explicit barrier command stops batching even between disjoint sprites
// that share a handle.
int case_explicit_barrier_blocks_merge()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));

	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(3, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	SPRITEBATCH_U64 atlas = h.b.created.back();
	h.reset_frame();

	h.push(1, 2, 2, 1, 1, 1, 0);
	h.barrier();
	h.push(3, 18, 2, 1, 1, 1, 0);
	int nb = h.flush();

	TASK_CHECK(nb == 2); // would be 1 without the barrier
	TASK_CHECK(h.b.batches.size() == 2);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[1].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites.size() == 1);
	TASK_CHECK(h.b.batches[1].sprites.size() == 1);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[1].sprites[0].image_id == 3);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// A sprite flagged as a barrier is submitted in place; nothing crosses it.
int case_barrier_sprite_in_place()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));
	add_premade(h, 2, 777, 8, 8);

	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(3, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	SPRITEBATCH_U64 atlas = h.b.created.back();
	h.reset_frame();

	h.push(1, 2, 2, 1, 1, 1, 0);
	h.push(2, 10, 2, 1, 1, 1, 0, SPRITEBATCH_ALPHA_ORDER_BARRIER);
	h.push(3, 18, 2, 1, 1, 1, 0);
	int nb = h.flush();

	TASK_CHECK(nb == 3);
	TASK_CHECK(h.b.batches.size() == 3);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[1].texture == 777); // barrier sprite, in place
	TASK_CHECK(h.b.batches[1].sprites.size() == 1);
	TASK_CHECK(h.b.batches[1].sprites[0].image_id == 2);
	TASK_CHECK(h.b.batches[2].texture == atlas);
	TASK_CHECK(h.b.batches[2].sprites[0].image_id == 3);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// Over-covering pixels (a conservative region) must only reduce batching,
// never corrupt the output.
int case_conservative_region_only_reduces()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));
	add_premade(h, 2, 777, 8, 8);

	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(3, 16, 0, 1, 1, 1, 0);
	h.flush();
	h.repack();
	SPRITEBATCH_U64 atlas = h.b.created.back();
	h.reset_frame();

	// Accurate disjoint rects: the middle sprite sits on its own handle, the
	// two atlas sprites merge around it -> 2 batches.
	h.push(1, 2, 2, 1, 1, 1, 0);
	h.push(2, 10, 2, 1, 1, 1, 0);
	h.push(3, 18, 2, 1, 1, 1, 0);
	int nb1 = h.flush();
	TASK_CHECK(nb1 == 2);
	TASK_CHECK(h.b.batches.size() == 2);
	TASK_CHECK(h.b.batches[0].texture == atlas);
	TASK_CHECK(h.b.batches[0].sprites.size() == 2);

	// Same draw, but the middle sprite reports an inflated coverage rect: the
	// trailing atlas sprite can no longer cross it -> 3 batches.
	h.push(1, 2, 2, 1, 1, 1, 0);
	spritebatch_sprite_t mid = make_sprite(2, 4, 4, 10, 2, 1, 1, 1, 0);
	spritebatch_alpha_rect_t inflated = { -50, -50, 50, 50 };
	h.push_rect(mid, inflated, 0);
	h.push(3, 18, 2, 1, 1, 1, 0);
	int nb2 = h.flush();
	TASK_CHECK(nb2 == 3);
	TASK_CHECK(h.b.batches.size() == 5);

	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

// ---------------------------------------------------------------------------
// compatibility group
// ---------------------------------------------------------------------------

// The legacy spritebatch_flush path keeps its existing behavior.
int case_legacy_default_flush()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));

	spritebatch_push(&h.sb, make_sprite(1, 4, 4, 2, 2, 1, 1, 1, 0));
	spritebatch_push(&h.sb, make_sprite(2, 4, 4, 10, 2, 1, 1, 1, 0));
	spritebatch_push(&h.sb, make_sprite(1, 4, 4, 18, 2, 1, 1, 1, 0));
	int nb = spritebatch_flush(&h.sb);

	TASK_CHECK(nb == (int)h.b.batches.size());
	TASK_CHECK(!h.b.batches.empty());
	int total = 0;
	int grouped = 1;
	for (size_t i = 0; i < h.b.batches.size(); ++i) {
		total += (int)h.b.batches[i].sprites.size();
		for (size_t k = 0; k < h.b.batches[i].sprites.size(); ++k) {
			if (h.b.batches[i].sprites[k].texture_id != h.b.batches[i].texture) grouped = 0;
		}
	}
	TASK_CHECK(total == 3); // every pushed sprite was delivered exactly once
	TASK_CHECK(grouped);    // each batch carries a single texture handle
	h.term();
	return 0;
}

int g_sorter_calls = 0;

void cb_counting_sorter(spritebatch_sprite_t* sprites, int count)
{
	++g_sorter_calls;
	// insertion sort by texture handle, the documented example use
	for (int i = 1; i < count; ++i) {
		spritebatch_sprite_t key = sprites[i];
		int j = i - 1;
		while (j >= 0 && sprites[j].texture_id > key.texture_id) {
			sprites[j + 1] = sprites[j];
			--j;
		}
		sprites[j + 1] = key;
	}
}

// A user-provided sprites_sorter_callback is still honored by the old mode.
int case_legacy_sorter_callback()
{
	g_sorter_calls = 0;
	Harness h;
	TASK_CHECK(h.init(cb_counting_sorter) == 0);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));

	spritebatch_push(&h.sb, make_sprite(1, 4, 4, 2, 2, 1, 1, 1, 0));
	spritebatch_push(&h.sb, make_sprite(2, 4, 4, 10, 2, 1, 1, 1, 0));
	spritebatch_push(&h.sb, make_sprite(1, 4, 4, 18, 2, 1, 1, 1, 0));
	int nb = spritebatch_flush(&h.sb);

	TASK_CHECK(g_sorter_calls == 1);
	TASK_CHECK(nb == 2); // sorter grouped the two img1 sprites together
	TASK_CHECK(h.b.batches.size() == 2);
	TASK_CHECK(h.b.batches[0].sprites.size() == 2);
	TASK_CHECK(h.b.batches[1].sprites.size() == 1);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[0].sprites[1].image_id == 1);
	TASK_CHECK(h.b.batches[1].sprites[0].image_id == 2);
	h.term();
	return 0;
}

// After defrag repacks images into a new atlas, batching must key on the
// handles flush actually delivers. Scripted non-monotonic handles and an
// interleaved multi-segment sequence prove handle identity (not image id or
// handle ordering) drives the compression.
int case_repack_out_of_order_handles()
{
	Harness h;
	TASK_CHECK(h.init() == 0);
	h.b.handle_script.push_back(900);
	h.b.handle_script.push_back(5);
	h.b.handle_script.push_back(700);
	h.b.handle_script.push_back(50);
	h.b.handle_script.push_back(42);
	h.add_image(1, 4, 4, make_rgba(200, 30, 30, 128));
	h.add_image(2, 4, 4, make_rgba(30, 200, 30, 200));
	h.add_image(3, 4, 4, make_rgba(30, 30, 220, 90));
	h.add_image(4, 4, 4, make_rgba(220, 200, 40, 160));

	// Warmup: images 1..3 become lonely textures with scripted handles.
	h.push(1, 0, 0, 1, 1, 1, 0);
	h.push(2, 8, 0, 1, 1, 1, 0);
	h.push(3, 16, 0, 1, 1, 1, 0);
	h.flush();
	TASK_CHECK(h.b.created.size() == 3);
	TASK_CHECK(h.b.created[0] == 900 && h.b.created[1] == 5 && h.b.created[2] == 700);

	// Repack: the three lonely textures are destroyed, one atlas appears.
	h.repack();
	TASK_CHECK(h.b.created.size() == 4);
	TASK_CHECK(h.b.created[3] == 50);
	TASK_CHECK(has_handle(h.b.destroyed, 900));
	TASK_CHECK(has_handle(h.b.destroyed, 5));
	TASK_CHECK(has_handle(h.b.destroyed, 700));
	h.reset_frame();

	// Multi-segment out-of-order sequence: atlas, lonely, atlas, lonely, atlas.
	// img4 shows up for the first time and lands on a fresh lonely handle (42),
	// which is *smaller* than the atlas handle (50) - ordering must not matter.
	h.push(1, 2, 2, 1, 1, 1, 0);
	h.push(4, 10, 2, 1, 1, 1, 0);
	h.push(2, 18, 2, 1, 1, 1, 0);
	h.push(4, 26, 2, 1, 1, 1, 0);
	h.push(3, 34, 2, 1, 1, 1, 0);
	int nb = h.flush();

	TASK_CHECK(h.b.created.size() == 5);
	TASK_CHECK(h.b.created[4] == 42);
	TASK_CHECK(nb == 2);
	TASK_CHECK(h.b.batches.size() == 2);
	TASK_CHECK(h.b.batches[0].texture == 50);
	TASK_CHECK(h.b.batches[0].sprites.size() == 3);
	TASK_CHECK(h.b.batches[0].sprites[0].image_id == 1);
	TASK_CHECK(h.b.batches[0].sprites[1].image_id == 2);
	TASK_CHECK(h.b.batches[0].sprites[2].image_id == 3);
	TASK_CHECK(h.b.batches[1].texture == 42);
	TASK_CHECK(h.b.batches[1].sprites.size() == 2);
	TASK_CHECK(h.b.batches[1].sprites[0].image_id == 4);
	TASK_CHECK(h.b.batches[1].sprites[1].image_id == 4);
	TASK_CHECK(h.fb_ok());
	h.term();
	return 0;
}

} // namespace

const struct task_case task_cases[] = {
	{ "normal", "aba_disjoint_merge", case_aba_disjoint_merge },
	{ "normal", "overlap_order_preserved", case_overlap_order_preserved },
	{ "normal", "rotated_cross", case_rotated_cross },
	{ "normal", "mirror_sizes", case_mirror_sizes },
	{ "boundary", "touching_edges_merge", case_touching_edges_merge },
	{ "boundary", "one_pixel_overlap_blocks", case_one_pixel_overlap_blocks },
	{ "boundary", "explicit_barrier_blocks_merge", case_explicit_barrier_blocks_merge },
	{ "boundary", "barrier_sprite_in_place", case_barrier_sprite_in_place },
	{ "boundary", "conservative_region_only_reduces", case_conservative_region_only_reduces },
	{ "compatibility", "legacy_default_flush", case_legacy_default_flush },
	{ "compatibility", "legacy_sorter_callback", case_legacy_sorter_callback },
	{ "compatibility", "repack_out_of_order_handles", case_repack_out_of_order_handles },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
