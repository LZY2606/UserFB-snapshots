/*
 * log_depth.c - regression tests for the optional floating point
 * logarithmic depth buffer of the off-screen TinyGL ZBuffer.
 *
 * The cases are organized through task_support/check.h in three groups:
 *   geometry   - ordering, perspective reconstruction, clipping, textures
 *   visibility - line/point occlusion, write mask, clear semantics
 *   lifecycle  - API validation, mode switching, resize, teardown
 */

#include <math.h>
#include <stdlib.h>

#include <GL/gl.h>
#include <zbuffer.h>
#include "../task_support/check.h"

#define WIDTH 48
#define HEIGHT 48

/* packed 32 bit framebuffer pixel helpers (0x00RRGGBB) */
#define PIX_R(p) (((p) >> 16) & 0xff)
#define PIX_G(p) (((p) >> 8) & 0xff)
#define PIX_B(p) ((p) & 0xff)

static ZBuffer* open_ctx(int w, int h) {
	ZBuffer* zb = ZB_open(w, h, ZB_MODE_RGBA, 0);
	if (zb == NULL)
		return NULL;
	glInit(zb);
	glViewport(0, 0, w, h);
	glEnable(GL_DEPTH_TEST);
	glClearColor(0, 0, 0, 0);
	/* GL-standard clear depth; integer mode ignores it, log mode maps it
	   to a far clear value of 0 so every fragment initially passes. */
	glClearDepth(1.0);
	return zb;
}

static void close_ctx(ZBuffer* zb) {
	glClose();
	ZB_close(zb);
}

/* frustum with near=1: eye coordinate for NDC (xn,yn) at distance d is
   (d*xn, d*yn, -d), which keeps test geometry easy to reason about. */
static void perspective(GLfloat near_p, GLfloat far_p) {
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glFrustum(-1.0, 1.0, -1.0, 1.0, near_p, far_p);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
}

static GLfloat eye_x(GLfloat ndc, GLfloat d) {
	return ndc * d;
}
static GLfloat eye_y(GLfloat ndc, GLfloat d) {
	return ndc * d;
}

/* axis-aligned quad at eye distance d spanning the given NDC box */
static void quad_ndc(GLfloat x0, GLfloat y0, GLfloat x1, GLfloat y1, GLfloat d) {
	glBegin(GL_QUADS);
	glVertex3f(eye_x(x0, d), eye_y(y0, d), -d);
	glVertex3f(eye_x(x1, d), eye_y(y0, d), -d);
	glVertex3f(eye_x(x1, d), eye_y(y1, d), -d);
	glVertex3f(eye_x(x0, d), eye_y(y1, d), -d);
	glEnd();
}

static int screen_x(GLfloat ndc, int w) {
	return (int)(ndc * (w - 0.5f) / 2.0f + (w - 0.5f) / 2.0f);
}
static int screen_y(GLfloat ndc, int h) {
	return (int)(-ndc * (h - 0.5f) / 2.0f + (h - 0.5f) / 2.0f);
}

static GLuint pixel(ZBuffer* zb, int x, int y) {
	return zb->pbuf[y * zb->xsize + x];
}

static int red_dominant(GLuint p) {
	return PIX_R(p) > PIX_G(p) + 40 && PIX_R(p) > PIX_B(p) + 40;
}
static int blue_dominant(GLuint p) {
	return PIX_B(p) > PIX_R(p) + 40 && PIX_B(p) > PIX_G(p) + 40;
}
static int green_dominant(GLuint p) {
	return PIX_G(p) > PIX_R(p) + 40 && PIX_G(p) > PIX_B(p) + 40;
}

/*
 * geometry: near and far surfaces keep distinct layers across a huge
 * eye-space span, in both draw orders. Fragments beyond the log range are
 * rejected even though they pass the GL frustum.
 */
static int log_orders_far_and_near(void) {
	ZBuffer* zb = open_ctx(WIDTH, HEIGHT);
	TASK_CHECK(zb != NULL);
	GLfloat d_near, d_far, center_log;
	int cx = screen_x(0.0f, WIDTH), cy = screen_y(0.0f, HEIGHT);
	int bx = screen_x(-0.85f, WIDTH), by = screen_y(0.85f, HEIGHT);

	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, 500.0f) == 1);
	TASK_CHECK(zb->log_depth != NULL);
	perspective(1.0f, 2000.0f);

	/* pass 1: far first, near second */
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glColor3f(0, 0, 1);
	quad_ndc(-1.0f, -1.0f, 1.0f, 1.0f, 300.0f);       /* far full screen */
	glColor3f(1, 0, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);         /* near centre */
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(blue_dominant(pixel(zb, bx, by)));            /* far-only border */
	center_log = zb->log_depth[cy * zb->xsize + cx];
	d_near = ZB_logEncode(zb, 5.0f);
	d_far = ZB_logEncode(zb, 300.0f);
	TASK_CHECK(fabsf(center_log - d_near) < 1e-5f);
	TASK_CHECK(d_near > d_far);

	/* pass 2: near first, far second - near still wins */
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glColor3f(1, 0, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	glColor3f(0, 0, 1);
	quad_ndc(-1.0f, -1.0f, 1.0f, 1.0f, 300.0f);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(fabsf(zb->log_depth[cy * zb->xsize + cx] - d_near) < 1e-5f);

	/* beyond the log far but inside the GL frustum: must not be submitted */
	glColor3f(0, 1, 0);
	quad_ndc(-1.0f, -1.0f, 1.0f, 1.0f, 800.0f);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(blue_dominant(pixel(zb, bx, by)));
	TASK_CHECK(fabsf(zb->log_depth[cy * zb->xsize + cx] - d_near) < 1e-5f);

	close_ctx(zb);
	return 0;
}

/*
 * geometry: a textured quad with strongly unequal clip-w and one vertex
 * behind the near plane, so clipping must generate new vertices. Texture
 * coordinates and the perspective distance channel both survive; the
 * unequal-w texture keeps its sampled position (left red / right blue).
 */
static int log_perspective_textured_clip(void) {
	ZBuffer* zb = open_ctx(WIDTH, HEIGHT);
	TASK_CHECK(zb != NULL);
	GLubyte* texels = malloc(256u * 256u * 3u);
	GLuint tex;
	int covered = 0, reds = 0, blues = 0, log_written = 0, i, n;
	GLfloat range_min = 1.0f, range_max = 0.0f;

	TASK_CHECK(texels != NULL);
	TASK_CHECK(ZB_setLogDepth(zb, 0.1f, 200.0f) == 1);
	perspective(0.1f, 1000.0f);

	for (i = 0; i < 256 * 256; i++) {
		int u = i % 256;
		texels[i * 3 + 0] = (u < 128) ? 255 : 0;
		texels[i * 3 + 1] = 0;
		texels[i * 3 + 2] = (u < 128) ? 0 : 255;
	}
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexImage2D(GL_TEXTURE_2D, 0, 3, 256, 256, 0, GL_RGB, GL_UNSIGNED_BYTE, texels);
	glEnable(GL_TEXTURE_2D);

	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glBegin(GL_QUADS);
	/* first corner is behind the GL near plane: forces clip generation */
	glTexCoord2f(0, 0);
	glVertex3f(-1.0f, -1.0f, -0.05f);
	glTexCoord2f(1, 0);
	glVertex3f(2.0f, -2.0f, -2.0f);
	glTexCoord2f(1, 1);
	glVertex3f(100.0f, 100.0f, -100.0f);
	glTexCoord2f(0, 1);
	glVertex3f(-50.0f, 50.0f, -50.0f);
	glEnd();

	n = zb->xsize * zb->ysize;
	for (i = 0; i < n; i++) {
		GLuint p = zb->pbuf[i];
		if (p != 0)
			covered++;
		if (red_dominant(p))
			reds++;
		if (blue_dominant(p))
			blues++;
		if (zb->log_depth[i] != 0.0f) {
			log_written++;
			if (zb->log_depth[i] < range_min)
				range_min = zb->log_depth[i];
			if (zb->log_depth[i] > range_max)
				range_max = zb->log_depth[i];
		}
	}
	TASK_CHECK(covered > 50);
	TASK_CHECK(reds > 0 && blues > 0);
	TASK_CHECK(log_written > 0);
	TASK_CHECK(range_min >= 0.0f && range_max <= 1.0f);

	glDisable(GL_TEXTURE_2D);
	free(texels);
	close_ctx(zb);
	return 0;
}

/*
 * visibility: points and lines join the same depth contract as triangles,
 * and disabling the depth test still lets colour through.
 */
static int log_lines_and_points_occlude(void) {
	ZBuffer* zb = open_ctx(WIDTH, HEIGHT);
	TASK_CHECK(zb != NULL);
	int cx = screen_x(0.0f, WIDTH), cy = screen_y(0.0f, HEIGHT);

	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, 500.0f) == 1);
	perspective(1.0f, 2000.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	/* far point and far diagonal line through the centre */
	glColor3f(0, 0, 1);
	glPointSize(1.0f);
	glBegin(GL_POINTS);
	glVertex3f(0.0f, 0.0f, -300.0f);
	glEnd();
	glBegin(GL_LINES);
	glVertex3f(eye_x(-0.6f, 300.0f), eye_y(-0.6f, 300.0f), -300.0f);
	glVertex3f(eye_x(0.6f, 300.0f), eye_y(0.6f, 300.0f), -300.0f);
	glEnd();

	/* near opaque quad covers the centre where the far line/point sit */
	glColor3f(1, 0, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));

	/* near point and near horizontal line stay visible */
	glColor3f(0, 1, 0);
	glBegin(GL_POINTS);
	glVertex3f(eye_x(0.8f, 5.0f), eye_y(0.8f, 5.0f), -5.0f);
	glEnd();
	glBegin(GL_LINES);
	glVertex3f(eye_x(-0.9f, 5.0f), eye_y(-0.8f, 5.0f), -5.0f);
	glVertex3f(eye_x(0.9f, 5.0f), eye_y(-0.8f, 5.0f), -5.0f);
	glEnd();
	{
		int px = screen_x(0.8f, WIDTH), py = screen_y(0.8f, HEIGHT);
		int lx = screen_x(0.0f, WIDTH), ly = screen_y(-0.8f, HEIGHT);
		TASK_CHECK(green_dominant(pixel(zb, px, py)));
		TASK_CHECK(green_dominant(pixel(zb, lx, ly)));
	}

	/* depth test off: a far fragment still paints colour */
	glDisable(GL_DEPTH_TEST);
	glColor3f(0, 0, 1);
	glBegin(GL_POINTS);
	glVertex3f(0.0f, 0.0f, -300.0f);
	glEnd();
	TASK_CHECK(blue_dominant(pixel(zb, cx, cy)));
	glEnable(GL_DEPTH_TEST);

	close_ctx(zb);
	return 0;
}

/*
 * visibility: the depth write mask gates both depth stores; a read-only
 * depth lets later geometry colour over earlier geometry.
 */
static int depth_mask_gates_both_stores(void) {
	ZBuffer* zb = open_ctx(WIDTH, HEIGHT);
	TASK_CHECK(zb != NULL);
	int cx = screen_x(0.0f, WIDTH), cy = screen_y(0.0f, HEIGHT);

	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, 500.0f) == 1);
	perspective(1.0f, 2000.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	glDepthMask(GL_FALSE);
	glColor3f(1, 0, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));                 /* colour written */
	TASK_CHECK(zb->log_depth[cy * zb->xsize + cx] == 0.0f); /* depth not */

	/* far quad passes against the untouched zero depth and overwrites */
	glColor3f(0, 0, 1);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 300.0f);
	TASK_CHECK(blue_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(zb->log_depth[cy * zb->xsize + cx] == 0.0f);

	glDepthMask(GL_TRUE);
	glColor3f(1, 0, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(zb->log_depth[cy * zb->xsize + cx] > 0.0f);

	/* same contract for the legacy integer store */
	TASK_CHECK(ZB_setLogDepth(zb, 0.0f, 0.0f) == 1);
	TASK_CHECK(zb->log_depth == NULL);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glDepthMask(GL_FALSE);
	glColor3f(0, 1, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(green_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(zb->zbuf[cy * zb->xsize + cx] == 0);
	glDepthMask(GL_TRUE);

	close_ctx(zb);
	return 0;
}

/*
 * visibility: glClearDepth maps to 1-clamp(v) in log mode, and a depth-only
 * clear leaves the colour buffer intact.
 */
static int clear_depth_mapping_and_colour_preserved(void) {
	ZBuffer* zb = open_ctx(WIDTH, HEIGHT);
	TASK_CHECK(zb != NULL);
	int cx = screen_x(0.0f, WIDTH), cy = screen_y(0.0f, HEIGHT);
	int i, n;

	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, 500.0f) == 1);
	perspective(1.0f, 2000.0f);

	glClearDepth(1.0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	n = zb->xsize * zb->ysize;
	for (i = 0; i < n; i++)
		TASK_CHECK(zb->log_depth[i] == 0.0f);

	glClearDepth(0.0);
	glClear(GL_DEPTH_BUFFER_BIT);
	for (i = 0; i < n; i++)
		TASK_CHECK(zb->log_depth[i] == 1.0f);

	glClearDepth(0.25);
	glClear(GL_DEPTH_BUFFER_BIT);
	TASK_CHECK(fabsf(zb->log_depth[cy * zb->xsize + cx] - 0.75f) < 1e-6f);

	/* restore a far clear value before drawing again */
	glClearDepth(1.0);
	glClear(GL_DEPTH_BUFFER_BIT);

	/* depth-only clear preserves colour but resets the depth */
	glColor3f(1, 0, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(fabsf(zb->log_depth[cy * zb->xsize + cx] - ZB_logEncode(zb, 5.0f)) < 1e-6f);
	glClearDepth(0.0);
	glClear(GL_DEPTH_BUFFER_BIT);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(zb->log_depth[cy * zb->xsize + cx] == 1.0f);

	close_ctx(zb);
	return 0;
}

/*
 * lifecycle: argument validation, the (0,0) off switch and state retention.
 */
static int api_validation(void) {
	ZBuffer* zb = open_ctx(WIDTH, HEIGHT);
	TASK_CHECK(zb != NULL);

	TASK_CHECK(zb->log_depth == NULL);
	TASK_CHECK(ZB_setLogDepth(zb, -1.0f, 10.0f) == 0);
	TASK_CHECK(zb->log_depth == NULL);
	TASK_CHECK(ZB_setLogDepth(zb, 0.0f, 5.0f) == 0);
	TASK_CHECK(zb->log_depth == NULL);
	TASK_CHECK(ZB_setLogDepth(zb, 5.0f, 2.0f) == 0);
	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, 1.0f) == 0);
	TASK_CHECK(ZB_setLogDepth(zb, INFINITY, 10.0f) == 0);
	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, NAN) == 0);
	TASK_CHECK(zb->log_depth == NULL);

	/* (0,0) while disabled is a successful no-op */
	TASK_CHECK(ZB_setLogDepth(zb, 0.0f, 0.0f) == 1);
	TASK_CHECK(zb->log_depth == NULL);

	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, 10.0f) == 1);
	TASK_CHECK(zb->log_depth != NULL);
	TASK_CHECK(zb->log_near == 1.0f && zb->log_far == 10.0f);

	/* invalid change keeps the existing range and mode */
	TASK_CHECK(ZB_setLogDepth(zb, 2.0f, 1.0f) == 0);
	TASK_CHECK(zb->log_depth != NULL);
	TASK_CHECK(zb->log_near == 1.0f && zb->log_far == 10.0f);

	TASK_CHECK(ZB_setLogDepth(zb, 0.0f, 0.0f) == 1);
	TASK_CHECK(zb->log_depth == NULL);

	close_ctx(zb);
	return 0;
}

/*
 * lifecycle: enabling, re-ranging and disabling reset depth but keep colour,
 * and the legacy integer path keeps its original ordering behaviour.
 */
static int mode_switch_resets_depth_keeps_colour(void) {
	ZBuffer* zb = open_ctx(WIDTH, HEIGHT);
	TASK_CHECK(zb != NULL);
	int cx = screen_x(0.0f, WIDTH), cy = screen_y(0.0f, HEIGHT);
	int i, n, depth_zeroed;

	perspective(1.0f, 2000.0f);

	/* legacy integer behaviour is unchanged before enabling the feature */
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glColor3f(0, 0, 1);
	quad_ndc(-1.0f, -1.0f, 1.0f, 1.0f, 300.0f);
	glColor3f(1, 0, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));

	/* enable: depth reset to zero, colour retained */
	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, 500.0f) == 1);
	n = zb->xsize * zb->ysize;
	depth_zeroed = 1;
	for (i = 0; i < n; i++)
		if (zb->log_depth[i] != 0.0f)
			depth_zeroed = 0;
	TASK_CHECK(depth_zeroed);
	TASK_CHECK(red_dominant(pixel(zb, cx, cy)));

	glColor3f(0, 1, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(green_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(zb->log_depth[cy * zb->xsize + cx] > 0.0f);

	/* re-range: depth reset to zero again, colour retained */
	TASK_CHECK(ZB_setLogDepth(zb, 2.0f, 800.0f) == 1);
	depth_zeroed = 1;
	for (i = 0; i < n; i++)
		if (zb->log_depth[i] != 0.0f)
			depth_zeroed = 0;
	TASK_CHECK(depth_zeroed);
	TASK_CHECK(green_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(zb->log_near == 2.0f && zb->log_far == 800.0f);

	/* disable: integer store reset to zero, colour retained, draws work */
	TASK_CHECK(ZB_setLogDepth(zb, 0.0f, 0.0f) == 1);
	TASK_CHECK(zb->zbuf[cy * zb->xsize + cx] == 0);
	TASK_CHECK(green_dominant(pixel(zb, cx, cy)));
	glColor3f(0, 0, 1);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(blue_dominant(pixel(zb, cx, cy)));
	TASK_CHECK(zb->zbuf[cy * zb->xsize + cx] != 0);

	close_ctx(zb);
	return 0;
}

/*
 * lifecycle: resize keeps mode and range, rebuilds and clears the depth, and
 * drawing continues on the resized buffer; close releases everything.
 */
static int resize_preserves_mode_and_continues(void) {
	ZBuffer* zb = open_ctx(WIDTH, HEIGHT);
	TASK_CHECK(zb != NULL);
	int i, n, depth_zeroed;

	TASK_CHECK(ZB_setLogDepth(zb, 1.0f, 100.0f) == 1);
	perspective(1.0f, 2000.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glColor3f(1, 0, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(zb->log_depth[(HEIGHT / 2) * zb->xsize + WIDTH / 2] > 0.0f);

	ZB_resize(zb, NULL, 64, 64);
	TASK_CHECK(zb->xsize == 64 && zb->ysize == 64);
	TASK_CHECK(zb->log_depth != NULL);
	TASK_CHECK(zb->log_near == 1.0f && zb->log_far == 100.0f);
	n = zb->xsize * zb->ysize;
	depth_zeroed = 1;
	for (i = 0; i < n; i++)
		if (zb->log_depth[i] != 0.0f)
			depth_zeroed = 0;
	TASK_CHECK(depth_zeroed);

	/* keep rendering through the GL context after the resize */
	glViewport(0, 0, 64, 64);
	perspective(1.0f, 2000.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glColor3f(0, 1, 0);
	quad_ndc(-0.5f, -0.5f, 0.5f, 0.5f, 5.0f);
	TASK_CHECK(green_dominant(pixel(zb, screen_x(0.0f, 64), screen_y(0.0f, 64))));
	TASK_CHECK(zb->log_depth[32 * zb->xsize + 32] > 0.0f);

	close_ctx(zb); /* releases the rebuilt log depth without leaking */
	return 0;
}

const struct task_case task_cases[] = {
	{"geometry", "log_orders_far_and_near", log_orders_far_and_near},
	{"geometry", "log_perspective_textured_clip", log_perspective_textured_clip},
	{"visibility", "log_lines_and_points_occlude", log_lines_and_points_occlude},
	{"visibility", "depth_mask_gates_both_stores", depth_mask_gates_both_stores},
	{"visibility", "clear_depth_mapping_and_colour_preserved", clear_depth_mapping_and_colour_preserved},
	{"lifecycle", "api_validation", api_validation},
	{"lifecycle", "mode_switch_resets_depth_keeps_colour", mode_switch_resets_depth_keeps_colour},
	{"lifecycle", "resize_preserves_mode_and_continues", resize_preserves_mode_and_continues},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
