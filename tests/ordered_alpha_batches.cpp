/*
	Regression tests for the ordered alpha mode of cute_spritebatch
	(sorting implementation in spritebatch_alpha_order.cpp).

	A recording backend simulates the texture store (including repacking done
	by spritebatch_defrag), records the real callback order, and blends every
	reported sprite into a small RGBA framebuffer using the texture handle and
	uvs actually delivered by spritebatch_flush. Each scenario is compared
	against a reference that blends the same sprites in submission order
	straight from the source image pixels.
*/

#define SPRITEBATCH_IMPLEMENTATION
#include "cute_spritebatch.h"
#include "task_review/check.h"

#include <math.h>
#include <string.h>
#include <vector>

namespace {

const int FB_W = 96;
const int FB_H = 96;
const int IMG = 8; // all test images are IMG x IMG RGBA

// Deterministic, translucent, per-image solid color.
void image_color(SPRITEBATCH_U64 id, unsigned char out[4])
{
	out[0] = (unsigned char)(40 + (id * 37) % 180);
	out[1] = (unsigned char)(40 + (id * 91) % 180);
	out[2] = (unsigned char)(40 + (id * 53) % 180);
	out[3] = (unsigned char)(96 + (id * 29) % 128);
}

void blend_px(unsigned char* d, const unsigned char s[4])
{
	unsigned a = s[3];
	unsigned ia = 255 - a;
	d[0] = (unsigned char)((s[0] * a + d[0] * ia) / 255);
	d[1] = (unsigned char)((s[1] * a + d[1] * ia) / 255);
	d[2] = (unsigned char)((s[2] * a + d[2] * ia) / 255);
	d[3] = (unsigned char)(a + (d[3] * ia) / 255);
}

struct Frame { unsigned char px[FB_H][FB_W][4]; };

void frame_clear(Frame& f, unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
	for (int y = 0; y < FB_H; ++y)
		for (int x = 0; x < FB_W; ++x) {
			f.px[y][x][0] = r;
			f.px[y][x][1] = g;
			f.px[y][x][2] = b;
			f.px[y][x][3] = a;
		}
}

void blend_rect(Frame& f, int x0, int y0, int x1, int y1, const unsigned char c[4])
{
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > FB_W) x1 = FB_W;
	if (y1 > FB_H) y1 = FB_H;
	for (int y = y0; y < y1; ++y)
		for (int x = x0; x < x1; ++x)
			blend_px(f.px[y][x], c);
}

// Conservative half-open device-pixel coverage for the default quad, exactly
// what a caller of the ordered API computes from its own transform: rotation,
// mirroring and a one-pixel sampling edge margin are all included.
void sprite_extent(const spritebatch_sprite_t& s, int* x0, int* y0, int* x1, int* y1)
{
	float hx = 0.5f * fabsf(s.geom.sx) * (float)s.w;
	float hy = 0.5f * fabsf(s.geom.sy) * (float)s.h;
	float c = fabsf(s.geom.c);
	float sn = fabsf(s.geom.s);
	float ex = c * hx + sn * hy;
	float ey = sn * hx + c * hy;
	*x0 = (int)floorf(s.geom.x - ex) - 1;
	*y0 = (int)floorf(s.geom.y - ey) - 1;
	*x1 = (int)ceilf(s.geom.x + ex) + 2;
	*y1 = (int)ceilf(s.geom.y + ey) + 2;
}

struct Texture {
	int w, h;
	bool alive;
	std::vector<unsigned char> px;
};

struct Draw {
	unsigned long long tex;
	float tag;  // geom.x, uniquely identifies the submission
	float u, v; // reported uv min
	int x0, y0, x1, y1;
	unsigned char c[4];
};

struct Backend {
	spritebatch_t sb;
	std::vector<Texture> textures; // handle = index + 1
	std::vector<Draw> draws;       // global callback order
	std::vector<int> batches;
	std::vector<unsigned long long> batch_tex;
	std::vector<int> batch_w;
	std::vector<int> batch_h;
	Frame fb;
	int errors;

	Backend() : errors(0) {}
};

void be_get_pixels(SPRITEBATCH_U64 image_id, void* buffer, int bytes_to_fill, void*)
{
	unsigned char c[4];
	image_color(image_id, c);
	unsigned char* p = (unsigned char*)buffer;
	for (int i = 0; i + 3 < bytes_to_fill; i += 4) {
		p[i + 0] = c[0];
		p[i + 1] = c[1];
		p[i + 2] = c[2];
		p[i + 3] = c[3];
	}
}

SPRITEBATCH_U64 be_generate(void* pixels, int w, int h, void* udata)
{
	Backend* be = (Backend*)udata;
	Texture t;
	t.w = w;
	t.h = h;
	t.alive = true;
	t.px.assign((unsigned char*)pixels, (unsigned char*)pixels + (size_t)w * (size_t)h * 4);
	be->textures.push_back(t);
	return (SPRITEBATCH_U64)be->textures.size();
}

void be_destroy(SPRITEBATCH_U64 texture_id, void* udata)
{
	Backend* be = (Backend*)udata;
	if (texture_id >= 1 && texture_id <= be->textures.size()) be->textures[texture_id - 1].alive = false;
	else be->errors++;
}

void be_batch(spritebatch_sprite_t* sprites, int count, int w, int h, void* udata)
{
	Backend* be = (Backend*)udata;
	be->batches.push_back(count);
	be->batch_tex.push_back(count > 0 ? sprites[0].texture_id : 0);
	be->batch_w.push_back(w);
	be->batch_h.push_back(h);
	for (int i = 0; i < count; ++i) {
		spritebatch_sprite_t& s = sprites[i];
		Draw d;
		d.tex = s.texture_id;
		d.tag = s.geom.x;
		d.u = s.minx;
		d.v = s.miny;
		sprite_extent(s, &d.x0, &d.y0, &d.x1, &d.y1);

		// Sample the color strictly through the handle + uvs flush handed us.
		unsigned char c[4] = { 0, 0, 0, 0 };
		if (s.texture_id < 1 || s.texture_id > be->textures.size()) {
			be->errors++;
		} else {
			Texture& t = be->textures[s.texture_id - 1];
			if (!t.alive || t.w != w || t.h != h) be->errors++;
			float u = 0.5f * (s.minx + s.maxx);
			float v = 0.5f * (s.miny + s.maxy);
			int tx = (int)(u * w);
			int ty = (int)(v * h);
			if (tx < 0) tx = 0;
			if (tx >= t.w) tx = t.w - 1;
			if (ty < 0) ty = 0;
			if (ty >= t.h) ty = t.h - 1;
			memcpy(c, &t.px[((size_t)ty * (size_t)t.w + (size_t)tx) * 4], 4);
		}
		memcpy(d.c, c, 4);
		be->draws.push_back(d);
		blend_rect(be->fb, d.x0, d.y0, d.x1, d.y1, c);
	}
}

void reverse_sprites(spritebatch_sprite_t* sprites, int count)
{
	for (int i = 0; i < count / 2; ++i) {
		spritebatch_sprite_t tmp = sprites[i];
		sprites[i] = sprites[count - 1 - i];
		sprites[count - 1 - i] = tmp;
	}
}

struct Submitted {
	spritebatch_sprite_t sprite;
	int x0, y0, x1, y1; // real draw extent, for the reference render
};

struct Harness {
	Backend be;
	spritebatch_t* sb;
	std::vector<Submitted> submitted;
	unsigned char bg[4];
	int init_ok;

	Harness(int atlas_dim, int lonely_flush)
	{
		spritebatch_config_t cfg;
		spritebatch_set_default_config(&cfg);
		cfg.atlas_width_in_pixels = atlas_dim;
		cfg.atlas_height_in_pixels = atlas_dim;
		cfg.lonely_buffer_count_till_flush = lonely_flush;
		cfg.batch_callback = &be_batch;
		cfg.get_pixels_callback = &be_get_pixels;
		cfg.generate_texture_callback = &be_generate;
		cfg.delete_texture_callback = &be_destroy;
		sb = &be.sb;
		init_ok = spritebatch_init(sb, &cfg, &be);
		spritebatch_set_ordered_alpha_mode(sb, 1);
		bg[0] = 10; bg[1] = 20; bg[2] = 30; bg[3] = 255;
		frame_clear(be.fb, bg[0], bg[1], bg[2], bg[3]);
	}
	~Harness() { if (!init_ok) spritebatch_term(sb); }

	void reset_stream()
	{
		be.draws.clear();
		be.batches.clear();
		be.batch_tex.clear();
		be.batch_w.clear();
		be.batch_h.clear();
		submitted.clear();
		frame_clear(be.fb, bg[0], bg[1], bg[2], bg[3]);
	}

	spritebatch_sprite_t make_sprite(SPRITEBATCH_U64 image, float x, float y, float sx, float sy, float c, float s)
	{
		spritebatch_sprite_t sp;
		memset(&sp, 0, sizeof(sp));
		sp.image_id = image;
		sp.w = IMG;
		sp.h = IMG;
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

	void submit(const spritebatch_sprite_t& sp)
	{
		Submitted sub;
		sub.sprite = sp;
		sprite_extent(sp, &sub.x0, &sub.y0, &sub.x1, &sub.y1);
		submitted.push_back(sub);
	}

	void push(SPRITEBATCH_U64 image, float x, float y, float sx = 1, float sy = 1, float c = 1, float s = 0)
	{
		spritebatch_sprite_t sp = make_sprite(image, x, y, sx, sy, c, s);
		int x0, y0, x1, y1;
		sprite_extent(sp, &x0, &y0, &x1, &y1);
		spritebatch_ordered_extent_t ext = { x0, y0, x1, y1 };
		spritebatch_push_ordered(sb, sp, ext);
		submit(sp);
	}

	// Push with a caller-supplied coverage rect (may be over- or under-sized
	// relative to the real draw extent; only ordering is affected).
	void push_cover(SPRITEBATCH_U64 image, float x, float y, spritebatch_ordered_extent_t cover)
	{
		spritebatch_sprite_t sp = make_sprite(image, x, y, 1, 1, 1, 0);
		spritebatch_push_ordered(sb, sp, cover);
		submit(sp);
	}

	void push_barrier_sprite(SPRITEBATCH_U64 image, float x, float y)
	{
		spritebatch_sprite_t sp = make_sprite(image, x, y, 1, 1, 1, 0);
		spritebatch_push_ordered_barrier(sb, sp);
		submit(sp);
	}

	void barrier() { spritebatch_push_barrier(sb); }

	void push_classic(SPRITEBATCH_U64 image, float x, float y)
	{
		spritebatch_sprite_t sp = make_sprite(image, x, y, 1, 1, 1, 0);
		spritebatch_push(sb, sp);
		submit(sp);
	}

	int flush() { return spritebatch_flush(sb); }

	// Reference: blend the submitted sprites in submission order, straight
	// from the source image colors, and compare with the real framebuffer.
	int pixels_match()
	{
		Frame ref;
		frame_clear(ref, bg[0], bg[1], bg[2], bg[3]);
		for (size_t i = 0; i < submitted.size(); ++i) {
			unsigned char c[4];
			image_color(submitted[i].sprite.image_id, c);
			blend_rect(ref, submitted[i].x0, submitted[i].y0, submitted[i].x1, submitted[i].y1, c);
		}
		return memcmp(&ref, &be.fb, sizeof(Frame)) == 0;
	}
};

// ---------------------------------------------------------------- normal --

// Non-overlapping A, B, A must compress three batches down to two.
int normal_aba_compresses_texture_batches()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 20, 40);
	h.push(2, 44, 40);
	h.push(1, 68, 40);
	TASK_CHECK(h.flush() == 2);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches.size() == 2);
	TASK_CHECK(h.be.batches[0] == 2);
	TASK_CHECK(h.be.batches[1] == 1);
	TASK_CHECK(h.be.batch_tex[0] != h.be.batch_tex[1]);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 20);
	TASK_CHECK(h.be.draws[1].tag == 68);
	TASK_CHECK(h.be.draws[2].tag == 44);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// Rotated quads whose conservative extents cross must keep submission order.
int normal_rotated_crossing_keeps_order()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	float c = 0.70710678f, s = 0.70710678f;
	h.push(1, 40, 40);              // [35,46) x [35,46)
	h.push(2, 45, 40, 1, 1, c, s);  // rotated 45 degrees, overlaps both
	h.push(1, 52, 40);              // overlaps the rotated sprite only
	TASK_CHECK(h.flush() == 3);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 40);
	TASK_CHECK(h.be.draws[1].tag == 45);
	TASK_CHECK(h.be.draws[2].tag == 52);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// Mirrored (negative scale) sizes still get conservative coverage; the
// overlapping mirrored pair keeps order, the disjoint mirrored sprite joins
// the first batch.
int normal_mirrored_sizes_keep_order()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 30, 40, -1, 1);   // mirrored on x
	h.push(2, 34, 40, 1, -2);   // mirrored on y, scaled, overlaps the first
	h.push(1, 70, 40, -2, -1);  // mirrored on both, disjoint
	TASK_CHECK(h.flush() == 2);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 30);
	TASK_CHECK(h.be.draws[1].tag == 70);
	TASK_CHECK(h.be.draws[2].tag == 34);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// An explicit barrier splits the stream: nothing crosses it, no batching
// merges across it, and the barrier itself draws nothing.
int normal_explicit_barrier_splits_segments()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 20, 40);
	h.push(2, 44, 40);
	h.barrier();
	h.push(1, 20, 64);
	h.push(2, 44, 64);
	TASK_CHECK(h.flush() == 4);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches.size() == 4);
	for (size_t i = 0; i < 4; ++i) TASK_CHECK(h.be.batches[i] == 1);
	TASK_CHECK(h.be.draws.size() == 4);
	TASK_CHECK(h.be.draws[0].tag == 20);
	TASK_CHECK(h.be.draws[1].tag == 44);
	TASK_CHECK(h.be.draws[2].tag == 20);
	TASK_CHECK(h.be.draws[3].tag == 44);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// A sprite marked as a barrier is submitted in place as its own batch.
int normal_barrier_sprite_submitted_in_place()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 20, 40);
	h.push_barrier_sprite(2, 44, 40);
	h.push(1, 68, 40);
	TASK_CHECK(h.flush() == 3);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches.size() == 3);
	TASK_CHECK(h.be.batches[0] == 1);
	TASK_CHECK(h.be.batches[1] == 1);
	TASK_CHECK(h.be.batches[2] == 1);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 20);
	TASK_CHECK(h.be.draws[1].tag == 44);
	TASK_CHECK(h.be.draws[2].tag == 68);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// After defrag repacks images into an atlas, batching must key on the final
// atlas handle and uvs handed to the callback, not on image ids.
int normal_repacked_atlas_handle_batches()
{
	Harness h(32, 3);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 8, 8);
	h.push(2, 24, 8);
	h.push(3, 40, 8);
	h.push(4, 56, 8);
	spritebatch_defrag(h.sb); // repack the four lonely textures into one atlas
	TASK_CHECK(h.flush() == 1);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches.size() == 1);
	TASK_CHECK(h.be.batches[0] == 4);
	TASK_CHECK(h.be.batch_w[0] == 32 && h.be.batch_h[0] == 32);
	SPRITEBATCH_U64 atlas = h.be.draws[0].tex;
	TASK_CHECK(atlas != 0);
	for (int i = 1; i < 4; ++i) TASK_CHECK(h.be.draws[i].tex == atlas);
	// Each image got its own uv slot inside the atlas.
	for (int i = 0; i < 4; ++i)
		for (int j = i + 1; j < 4; ++j)
			TASK_CHECK(h.be.draws[i].u != h.be.draws[j].u || h.be.draws[i].v != h.be.draws[j].v);
	TASK_CHECK(h.pixels_match());

	// Interleaved image ids that now share the repacked atlas merge fully.
	h.reset_stream();
	h.push(1, 8, 40);
	h.push(2, 24, 40);
	h.push(1, 40, 40);
	h.push(2, 56, 40);
	TASK_CHECK(h.flush() == 1);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches.size() == 1);
	TASK_CHECK(h.be.batches[0] == 4);
	TASK_CHECK(h.be.batch_tex[0] == atlas);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// Multiple atlases with out-of-order handles: the interleaved stream must
// compress to exactly one batch per final atlas handle.
int normal_interleaved_atlas_handles()
{
	Harness h(16, 3); // 16x16 atlas fits four 8x8 images -> two atlases
	TASK_CHECK(h.init_ok == 0);
	for (int i = 1; i <= 8; ++i) h.push((SPRITEBATCH_U64)i, 8.0f + (i - 1) * 11.0f, 8);
	spritebatch_defrag(h.sb);
	TASK_CHECK(h.flush() == 2);
	TASK_CHECK(h.be.errors == 0);
	SPRITEBATCH_U64 h1 = h.be.draws[0].tex;
	SPRITEBATCH_U64 h2 = h.be.draws[4].tex;
	TASK_CHECK(h1 != 0 && h2 != 0 && h1 != h2);
	TASK_CHECK(h.be.draws[3].tex == h1);
	TASK_CHECK(h.be.draws[7].tex == h2);
	TASK_CHECK(h.pixels_match());

	h.reset_stream();
	int order[8] = { 1, 5, 2, 6, 1, 5, 2, 6 };
	for (int i = 0; i < 8; ++i) h.push((SPRITEBATCH_U64)order[i], 8.0f + i * 11.0f, 40);
	TASK_CHECK(h.flush() == 2);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches.size() == 2);
	TASK_CHECK(h.be.batches[0] == 4);
	TASK_CHECK(h.be.batches[1] == 4);
	TASK_CHECK(h.be.batch_tex[0] == h1);
	TASK_CHECK(h.be.batch_tex[1] == h2);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// -------------------------------------------------------------- boundary --

// Empty flushes and stray barriers produce no batches and no draws.
int boundary_empty_flush_and_stray_barriers()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	TASK_CHECK(h.flush() == 0);
	TASK_CHECK(h.be.draws.empty());
	h.barrier();
	h.barrier();
	TASK_CHECK(h.flush() == 0);
	TASK_CHECK(h.be.draws.empty());
	h.barrier();
	h.push(1, 40, 40);
	h.barrier();
	TASK_CHECK(h.flush() == 1);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches.size() == 1);
	TASK_CHECK(h.be.batches[0] == 1);
	TASK_CHECK(h.be.draws.size() == 1);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// Half-open extents that merely touch do not overlap, so A, B, A still
// compresses to two batches.
int boundary_touching_edges_do_not_overlap()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 40, 40); // [35,46)
	h.push(2, 51, 40); // [46,57) touches the first
	h.push(1, 62, 40); // [57,68) touches the second
	TASK_CHECK(h.flush() == 2);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches[0] == 2);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 40);
	TASK_CHECK(h.be.draws[1].tag == 62);
	TASK_CHECK(h.be.draws[2].tag == 51);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// A wildly over-conservative coverage rect only reduces batching; the sprite
// is still drawn with its real transform and order is preserved.
int boundary_conservative_cover_only_reduces_batching()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 20, 40);
	spritebatch_ordered_extent_t cover = { 0, 0, FB_W, FB_H };
	h.push_cover(2, 44, 40, cover);
	h.push(1, 68, 40);
	TASK_CHECK(h.flush() == 3);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 20);
	TASK_CHECK(h.be.draws[1].tag == 44);
	TASK_CHECK(h.be.draws[2].tag == 68);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// A zero-area coverage rect overlaps nothing, so the sprite may be reordered
// freely even though its real quad sits between the other two.
int boundary_empty_cover_reorders_freely()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 20, 40);
	spritebatch_ordered_extent_t empty = { 50, 50, 50, 50 };
	h.push_cover(2, 44, 40, empty);
	h.push(1, 68, 40);
	TASK_CHECK(h.flush() == 2);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches[0] == 2);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 20);
	TASK_CHECK(h.be.draws[1].tag == 68);
	TASK_CHECK(h.be.draws[2].tag == 44);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// ---------------------------------------------------------- compatibility --

// With ordered mode disabled the existing flush behavior is untouched:
// submission order runs of equal texture, no reordering.
int compat_default_mode_keeps_existing_behavior()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	spritebatch_set_ordered_alpha_mode(h.sb, 0);
	h.push_classic(1, 20, 40);
	h.push_classic(2, 44, 40);
	h.push_classic(1, 68, 40);
	TASK_CHECK(h.flush() == 3);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 20);
	TASK_CHECK(h.be.draws[1].tag == 44);
	TASK_CHECK(h.be.draws[2].tag == 68);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// Baseline-style: two adjacent sprites of one image still batch to one call.
int compat_same_texture_single_batch()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	spritebatch_set_ordered_alpha_mode(h.sb, 0);
	h.push_classic(1, 20, 40);
	h.push_classic(1, 44, 40);
	TASK_CHECK(h.flush() == 1);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches.size() == 1);
	TASK_CHECK(h.be.batches[0] == 2);
	TASK_CHECK(h.pixels_match());
	return 0;
}

// The old sprites_sorter_callback keeps full control when ordered mode is off.
int compat_custom_sorter_callback_unchanged()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	spritebatch_set_ordered_alpha_mode(h.sb, 0);
	h.sb->sprites_sorter_callback = &reverse_sprites;
	h.push_classic(1, 20, 40);
	h.push_classic(2, 44, 40);
	h.push_classic(3, 68, 40);
	TASK_CHECK(h.flush() == 3);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.draws.size() == 3);
	TASK_CHECK(h.be.draws[0].tag == 68);
	TASK_CHECK(h.be.draws[1].tag == 44);
	TASK_CHECK(h.be.draws[2].tag == 20);
	return 0;
}

// The mode can be toggled per flush; disabling restores the classic path.
int compat_mode_toggle()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push(1, 20, 40);
	h.push(2, 44, 40);
	h.push(1, 68, 40);
	TASK_CHECK(h.flush() == 2); // ordered: compressed
	TASK_CHECK(h.pixels_match());

	h.reset_stream();
	spritebatch_set_ordered_alpha_mode(h.sb, 0);
	h.push_classic(1, 20, 40);
	h.push_classic(2, 44, 40);
	h.push_classic(1, 68, 40);
	TASK_CHECK(h.flush() == 3); // classic behavior restored
	TASK_CHECK(h.pixels_match());

	h.reset_stream();
	spritebatch_set_ordered_alpha_mode(h.sb, 1);
	h.push(1, 20, 40);
	h.push(2, 44, 40);
	h.push(1, 68, 40);
	TASK_CHECK(h.flush() == 2); // ordered again
	TASK_CHECK(h.pixels_match());
	TASK_CHECK(h.be.errors == 0);
	return 0;
}

// Classic spritebatch_push inside ordered mode gets a zero coverage rect, so
// it overlaps nothing and can be batched freely.
int compat_classic_push_in_ordered_mode()
{
	Harness h(32, 8);
	TASK_CHECK(h.init_ok == 0);
	h.push_classic(1, 20, 40);
	h.push_classic(2, 44, 40);
	h.push_classic(1, 68, 40);
	TASK_CHECK(h.flush() == 2);
	TASK_CHECK(h.be.errors == 0);
	TASK_CHECK(h.be.batches[0] == 2);
	TASK_CHECK(h.pixels_match());
	return 0;
}

} // namespace

const task_case task_cases[] = {
	{ "normal", "aba_compresses_texture_batches", normal_aba_compresses_texture_batches },
	{ "normal", "rotated_crossing_keeps_order", normal_rotated_crossing_keeps_order },
	{ "normal", "mirrored_sizes_keep_order", normal_mirrored_sizes_keep_order },
	{ "normal", "explicit_barrier_splits_segments", normal_explicit_barrier_splits_segments },
	{ "normal", "barrier_sprite_submitted_in_place", normal_barrier_sprite_submitted_in_place },
	{ "normal", "repacked_atlas_handle_batches", normal_repacked_atlas_handle_batches },
	{ "normal", "interleaved_atlas_handles", normal_interleaved_atlas_handles },
	{ "boundary", "empty_flush_and_stray_barriers", boundary_empty_flush_and_stray_barriers },
	{ "boundary", "touching_edges_do_not_overlap", boundary_touching_edges_do_not_overlap },
	{ "boundary", "conservative_cover_only_reduces_batching", boundary_conservative_cover_only_reduces_batching },
	{ "boundary", "empty_cover_reorders_freely", boundary_empty_cover_reorders_freely },
	{ "compatibility", "default_mode_keeps_existing_behavior", compat_default_mode_keeps_existing_behavior },
	{ "compatibility", "same_texture_single_batch", compat_same_texture_single_batch },
	{ "compatibility", "custom_sorter_callback_unchanged", compat_custom_sorter_callback_unchanged },
	{ "compatibility", "mode_toggle", compat_mode_toggle },
	{ "compatibility", "classic_push_in_ordered_mode", compat_classic_push_in_ordered_mode },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
