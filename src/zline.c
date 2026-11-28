#include "../include/zbuffer.h"
#include <stdlib.h>

#define ZCMP(z, zpix) (!(zbdt) || z >= (zpix))

/* TODO: Implement point size. */
/* TODO: Implement blending for lines and points. */

/* logarithmic depth point: one eye distance is carried on the vertex, the
   fragment is rejected outside [near,far] and only encoded when drawn. */
static void ZB_plot_log(ZBuffer* zb, ZBufferPoint* p) {
	GLint y, x;
	GLubyte zbdw = zb->depth_write;
	GLubyte zbdt = zb->depth_test;
	GLfloat zbps = zb->pointsize;
	GLfloat d = p->dist;
	PIXEL col = RGB_TO_PIXEL(p->r, p->g, p->b);
	GLfloat D;

	if (!(d >= zb->log_near && d <= zb->log_far))
		return;
	D = ZB_logEncode(zb, d);

	if (zbps == 1) {
		GLfloat* pz = zb->log_depth + (p->y * zb->xsize + p->x);
		PIXEL* pp = (PIXEL*)((GLbyte*)zb->pbuf + zb->linesize * p->y + p->x * PSZB);
		if (!zbdt || D >= *pz) {
			*pp = col;
			if (zbdw)
				*pz = D;
		}
		return;
	}

	{
		GLfloat hzbps = zbps / 2.0f;
		GLint bx = (GLfloat)p->x - hzbps;
		GLint ex = (GLfloat)p->x + hzbps;
		GLint by = (GLfloat)p->y - hzbps;
		GLint ey = (GLfloat)p->y + hzbps;
		bx = (bx < 0) ? 0 : bx;
		by = (by < 0) ? 0 : by;
		ex = (ex > zb->xsize) ? zb->xsize : ex;
		ey = (ey > zb->ysize) ? zb->ysize : ey;
		for (y = by; y < ey; y++)
			for (x = bx; x < ex; x++) {
				GLfloat* pz = zb->log_depth + (y * zb->xsize + x);
				PIXEL* pp = (PIXEL*)((GLbyte*)zb->pbuf + zb->linesize * y + x * PSZB);
				if (!zbdt || D >= *pz) {
					*pp = col;
					if (zbdw)
						*pz = D;
				}
			}
	}
}

void ZB_plot(ZBuffer* zb, ZBufferPoint* p) {

	GLint zz, y, x;
	GLubyte zbdw = zb->depth_write;
	GLubyte zbdt = zb->depth_test;
	GLfloat zbps = zb->pointsize;
	TGL_BLEND_VARS

	if (zb->log_depth) {
		ZB_plot_log(zb, p);
		return;
	}

	zz = p->z >> ZB_POINT_Z_FRAC_BITS;

	if (zbps == 1) {
		GLushort* pz;
		PIXEL* pp;
		pz = zb->zbuf + (p->y * zb->xsize + p->x);
		pp = (PIXEL*)((GLbyte*)zb->pbuf + zb->linesize * p->y + p->x * PSZB);

		if (ZCMP(zz, *pz)) {
#if TGL_FEATURE_BLEND == 1
			if (!zb->enable_blend)
				*pp = RGB_TO_PIXEL(p->r, p->g, p->b);
			else
				TGL_BLEND_FUNC_RGB(p->r, p->g, p->b, (*pp))
#else
			*pp = RGB_TO_PIXEL(p->r, p->g, p->b);
#endif
			if (zbdw)
				*pz = zz;
		}
	} else {
		PIXEL col = RGB_TO_PIXEL(p->r, p->g, p->b);
		GLfloat hzbps = zbps / 2.0f;
		GLint bx = (GLfloat)p->x - hzbps;
		GLint ex = (GLfloat)p->x + hzbps;
		GLint by = (GLfloat)p->y - hzbps;
		GLint ey = (GLfloat)p->y + hzbps;
		bx = (bx < 0) ? 0 : bx;
		by = (by < 0) ? 0 : by;
		ex = (ex > zb->xsize) ? zb->xsize : ex;
		ey = (ey > zb->ysize) ? zb->ysize : ey;
		for (y = by; y < ey; y++)
			for (x = bx; x < ex; x++) {
				GLushort* pz = zb->zbuf + (y * zb->xsize + x);
				PIXEL* pp = (PIXEL*)((GLbyte*)zb->pbuf + zb->linesize * y + x * PSZB);

				if (ZCMP(zz, *pz)) {
#if TGL_FEATURE_BLEND == 1
					if (!zb->enable_blend)
						*pp = col;
					else
						TGL_BLEND_FUNC_RGB(p->r, p->g, p->b, (*pp))
#else
					*pp = col;
#endif
					if (zbdw)
						*pz = zz;
				}
			}
	}
}

/* logarithmic depth line. 1/w and d/w are affine in screen space, so they
   are stepped per rasterized pixel and d is rebuilt from their ratio. The
   stored log value is only computed for fragments that pass the range test. */
static void ZB_line_log(ZBuffer* zb, ZBufferPoint* p1, ZBufferPoint* p2, GLint interp_rgb) {
	GLint x0 = p1->x, y0 = p1->y;
	GLint x1 = p2->x, y1 = p2->y;
	GLint dx = abs(x1 - x0), dy = abs(y1 - y0);
	GLint sx = (x0 < x1) ? 1 : -1;
	GLint sy = (y0 < y1) ? 1 : -1;
	GLint err = dx - dy;
	GLint steps = (dx > dy) ? dx : dy;
	GLint n = steps;
	GLfloat iw = p1->winv, q = p1->dist * p1->winv;
	GLfloat diw, dq;
	GLuint r = p1->r << 8, g = p1->g << 8, b = p1->b << 8;
	GLint rinc = 0, ginc = 0, binc = 0;
	GLubyte zbdw = zb->depth_write;
	GLubyte zbdt = zb->depth_test;

	if (n <= 0) {
		ZB_plot_log(zb, p1);
		return;
	}
	diw = (p2->winv - p1->winv) / n;
	dq = (p2->dist * p2->winv - q) / n;
	if (interp_rgb) {
		rinc = ((p2->r - p1->r) << 8) / n;
		ginc = ((p2->g - p1->g) << 8) / n;
		binc = ((p2->b - p1->b) << 8) / n;
	}

	for (;;) {
		GLfloat d = q / iw;
		if (d >= zb->log_near && d <= zb->log_far && x0 >= 0 && y0 >= 0 && x0 < zb->xsize && y0 < zb->ysize) {
			GLfloat D = ZB_logEncode(zb, d);
			GLint idx = y0 * zb->xsize + x0;
			GLfloat* pz = zb->log_depth + idx;
			PIXEL* pp = (PIXEL*)((GLbyte*)zb->pbuf + zb->linesize * y0 + x0 * PSZB);
			if (!zbdt || D >= *pz) {
				*pp = RGB_TO_PIXEL(r >> 8, g >> 8, b >> 8);
				if (zbdw)
					*pz = D;
			}
		}
		if (x0 == x1 && y0 == y1)
			break;
		{
			GLint e2 = 2 * err;
			if (e2 > -dy) {
				err -= dy;
				x0 += sx;
			}
			if (e2 < dx) {
				err += dx;
				y0 += sy;
			}
		}
		iw += diw;
		q += dq;
		r += rinc;
		g += ginc;
		b += binc;
	}
}

#define INTERP_Z
static void ZB_line_flat_z(ZBuffer* zb, ZBufferPoint* p1, ZBufferPoint* p2, GLint color) {

	GLubyte zbdt = zb->depth_test;
	GLubyte zbdw = zb->depth_write;
#include "zline.h"
}

/* line with color GLinterpolation */
#define INTERP_Z
#define INTERP_RGB
static void ZB_line_interp_z(ZBuffer* zb, ZBufferPoint* p1, ZBufferPoint* p2) {

	GLubyte zbdt = zb->depth_test;
	GLubyte zbdw = zb->depth_write;
#include "zline.h"
}

/* no Z GLinterpolation */

static void ZB_line_flat(ZBuffer* zb, ZBufferPoint* p1, ZBufferPoint* p2, GLint color) {


#include "zline.h"
}

#define INTERP_RGB
static void ZB_line_interp(ZBuffer* zb, ZBufferPoint* p1, ZBufferPoint* p2) {

#include "zline.h"
}

void ZB_line_z(ZBuffer* zb, ZBufferPoint* p1, ZBufferPoint* p2) {
	GLint color1, color2;

	if (zb->log_depth) {
		color1 = RGB_TO_PIXEL(p1->r, p1->g, p1->b);
		color2 = RGB_TO_PIXEL(p2->r, p2->g, p2->b);
		ZB_line_log(zb, p1, p2, color1 != color2);
		return;
	}

	color1 = RGB_TO_PIXEL(p1->r, p1->g, p1->b);
	color2 = RGB_TO_PIXEL(p2->r, p2->g, p2->b);

	/* choose if the line should have its color GLinterpolated or not */
	if (color1 == color2) {
		ZB_line_flat_z(zb, p1, p2, color1);
	} else {
		ZB_line_interp_z(zb, p1, p2);
	}
}

void ZB_line(ZBuffer* zb, ZBufferPoint* p1, ZBufferPoint* p2) {
	GLint color1, color2;

	if (zb->log_depth) {
		color1 = RGB_TO_PIXEL(p1->r, p1->g, p1->b);
		color2 = RGB_TO_PIXEL(p2->r, p2->g, p2->b);
		ZB_line_log(zb, p1, p2, color1 != color2);
		return;
	}

	color1 = RGB_TO_PIXEL(p1->r, p1->g, p1->b);
	color2 = RGB_TO_PIXEL(p2->r, p2->g, p2->b);

	/* choose if the line should have its color GLinterpolated or not */
	if (color1 == color2) {
		ZB_line_flat(zb, p1, p2, color1);
	} else {
		ZB_line_interp(zb, p1, p2);
	}
}
