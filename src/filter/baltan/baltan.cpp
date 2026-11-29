/*
 *
 * BaltanTV - like StreakTV, but following for a long time
 * Copyright (C) 2001 FUKUCHI Kentarou
 * ported to FreeJ by jaromil
 *
 * 2009/8/26
 *   Ported to frei0r from the old FreeJ filter API
 *   -Jaromil
 *
 * This source code  is free software; you can  redistribute it and/or
 * modify it under the terms of the GNU Public License as published by
 * the Free Software  Foundation; either version 3 of  the License, or
 * (at your option) any later version.
 *
 * This source code is distributed in the hope that it will be useful,
 * but  WITHOUT ANY  WARRANTY; without  even the  implied  warranty of
 * MERCHANTABILITY or FITNESS FOR  A PARTICULAR PURPOSE.  Please refer
 * to the GNU Public License for more details.
 *
 * You should  have received  a copy of  the GNU Public  License along
 * with this source code; if  not, write to: Free Software Foundation,
 * Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include <stdlib.h>
#include <string.h>

#include <frei0r.hpp>
#include "camera_motion.h"

#define PLANES 32

#define STRIDE 8
#define STRIDE2 16 /* (STRIDE*2) */
#define STRIDE3 24 /* (STRIDE*3) */

// freej compat facilitator
namespace {

typedef struct {
  int16_t w;
  int16_t h;
  uint8_t bpp;
  uint32_t size;
} ScreenGeometry;


class Baltan: public frei0r::filter {

public:
  Baltan(int wdt, int hgt);
  ~Baltan();

  virtual void update(double time,
                      uint32_t* out,
                      const uint32_t* in);

private:
  ScreenGeometry geo;

  void _init(int wdt, int hgt);
  void shift_planes(int dx, int dy);

  uint32_t *planebuf;
  uint32_t *planetable[PLANES];
  int plane;
  int pixels;

  bool camera_compensation;
  bool last_compensation;
  bool have_prev;
  uint32_t *prev_frame;
  uint32_t *shift_tmp;
};

Baltan::Baltan(int wdt, int hgt) {
  int i;

  _init(wdt, hgt);
  pixels = geo.w*geo.h;

  camera_compensation = false;
  last_compensation = false;
  have_prev = false;
  register_param(camera_compensation,
                 "Camera Compensation",
                 "Move the feedback history with the camera translation estimated from consecutive input frames");

  planebuf =  (uint32_t*)calloc(geo.size ? geo.size : 1, PLANES);
  prev_frame = (uint32_t*)calloc(pixels ? pixels : 1, sizeof(uint32_t));
  shift_tmp = (uint32_t*)calloc(pixels ? pixels : 1, sizeof(uint32_t));

  for(i=0;i<PLANES;i++)
    planetable[i] = &planebuf[pixels*i];

  plane = 0;
}

Baltan::~Baltan() {
  free(planebuf);
  free(prev_frame);
  free(shift_tmp);
}

void Baltan::shift_planes(int dx, int dy) {
  int w = geo.w;
  int h = geo.h;
  int p, x, y;

  for(p=0; p<PLANES; p++) {
    uint32_t *plane_pixels = planetable[p];
    for(y=0; y<h; y++) {
      int sy = y - dy;
      for(x=0; x<w; x++) {
        int sx = x - dx;
        uint32_t v = 0;
        if(sx>=0 && sx<w && sy>=0 && sy<h)
          v = plane_pixels[sy*w + sx];
        shift_tmp[y*w + x] = v;
      }
    }
    memcpy(plane_pixels, shift_tmp, pixels*sizeof(uint32_t));
  }
}

void Baltan::update(double time,
                    uint32_t* out,
                    const uint32_t* in) {
  int i, cf;

  uint32_t *src = (uint32_t*)in;
  uint32_t *dst = (uint32_t*)out;

  bool comp = camera_compensation;
  bool restart = (comp != last_compensation);
  if(comp && !have_prev)
    restart = true;
  if(comp && !restart) {
    int dx = 0, dy = 0;
    if(f0r_camera_translation(prev_frame, in,
                              (unsigned)geo.w, (unsigned)geo.h, &dx, &dy))
      shift_planes(dx, dy);
    else
      restart = true;
  }
  if(restart) {
    memset(planebuf, 0, (size_t)geo.size*PLANES);
    plane = 0;
  }
  if(comp) {
    memcpy(prev_frame, in, geo.size);
    have_prev = true;
  } else {
    have_prev = false;
  }
  last_compensation = comp;

  for(i=0; i<pixels; i++)
    planetable[plane][i] = (src[i] & 0xfcfcfc)>>2;
  

  cf = plane & (STRIDE-1);
  
  for(i=0; i<pixels; i++) {
    dst[i] = (src[i]&0xFF000000)
      |(planetable[cf][i]
	+ planetable[cf+STRIDE][i]
	+ planetable[cf+STRIDE2][i]
	+ planetable[cf+STRIDE3][i]);
    planetable[plane][i] = (dst[i]&0xfcfcfc)>>2;
  }


  plane++;
  plane = plane & (PLANES-1);
  
}

void Baltan::_init(int wdt, int hgt) {
  geo.w = wdt;
  geo.h = hgt;
  geo.bpp = 32;
  geo.size = geo.w*geo.h*(geo.bpp/8);
}

} // namespace

static frei0r::construct<Baltan> plugin("Baltan",
				  "delayed alpha smoothed blit of time",
				  "Kentaro, Jaromil",
				  3,1);
