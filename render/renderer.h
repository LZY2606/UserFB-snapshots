#pragma once

#include "fwd.h"
#include "pixel.h"
#include "texture.h"
#include <stdbool.h>

struct Renderer {
  Renderable *root_renderable;

  Texture framebuffer;
  Pixel clear_color;
  bool clear;

  Mat4 camera_projection;
  Mat4 camera_view;

  Backend *backend;

  // Rendering optimizations
  bool enable_backface_culling;
  bool enable_frustum_culling;
  bool enable_early_z_test;

  // Wave-field work actually performed during the current renderer_render()
  // call. Reset to zero at the start of every frame; wave queries on
  // materials without a binding contribute nothing.
  size_t wave_queries;
  size_t wave_leaf_evaluations;
  size_t wave_node_visits;
};

extern int renderer_render(Renderer *);

extern int renderer_init(Renderer *, Vec2i size, Backend *backend);

extern int renderer_set_root_renderable(Renderer *renderer, Renderable *root);

// Optimization configuration functions
extern void renderer_enable_backface_culling(Renderer *renderer, bool enable);
extern void renderer_enable_frustum_culling(Renderer *renderer, bool enable);
extern void renderer_enable_early_z_test(Renderer *renderer, bool enable);
extern void renderer_set_all_optimizations(Renderer *renderer, bool enable);
