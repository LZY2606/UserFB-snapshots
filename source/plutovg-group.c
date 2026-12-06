#include "plutovg-private.h"
#include "plutovg-utils.h"

static void plutovg_group_snapshot(plutovg_canvas_t* canvas, plutovg_group_t* group)
{
    const int npixels = group->width * group->height;
    float* color = group->color;
    float* backdrop = group->backdrop;
    if(group->isolated) {
        memset(color, 0, npixels * 4 * sizeof(float));
        return;
    }

    plutovg_group_t* parent = group->parent;
    if(parent) {
        memcpy(color, parent->color, npixels * 4 * sizeof(float));
        memcpy(backdrop, parent->color, npixels * 4 * sizeof(float));
    } else {
        const plutovg_surface_t* surface = canvas->surface;
        for(int y = 0; y < group->height; ++y) {
            const uint32_t* src = (const uint32_t*)(surface->data + y * surface->stride);
            float* dst = color + y * group->width * 4;
            float* bd = backdrop + y * group->width * 4;
            for(int x = 0; x < group->width; ++x) {
                uint32_t p = src[x];
                dst[0] = bd[0] = plutovg_red(p) / 255.f;
                dst[1] = bd[1] = plutovg_green(p) / 255.f;
                dst[2] = bd[2] = plutovg_blue(p) / 255.f;
                dst[3] = bd[3] = plutovg_alpha(p) / 255.f;
                dst += 4;
                bd += 4;
            }
        }
    }
}

bool plutovg_canvas_begin_group(plutovg_canvas_t* canvas, bool isolated, bool knockout, float opacity)
{
    if(!isfinite(opacity) || opacity < 0.f || opacity > 1.f)
        return false;
    plutovg_group_t* group = malloc(sizeof(plutovg_group_t));
    group->isolated = isolated;
    group->knockout = knockout;
    group->opacity = opacity;
    group->width = canvas->surface->width;
    group->height = canvas->surface->height;
    const int npixels = group->width * group->height;
    group->color = malloc(npixels * 4 * sizeof(float));
    group->backdrop = isolated ? NULL : malloc(npixels * 4 * sizeof(float));
    group->alpha = calloc(npixels, sizeof(float));
    group->shape = calloc(npixels, sizeof(float));
    group->parent = canvas->group;
    plutovg_group_snapshot(canvas, group);

    group->saved_path = canvas->path;
    plutovg_canvas_save(canvas);
    group->base_state = canvas->state;
    group->parent_boundary = canvas->group_boundary;
    canvas->group_boundary = group->base_state;
    canvas->path = plutovg_path_create();
    canvas->group = group;
    return true;
}

static void plutovg_group_composite_object(plutovg_group_t* group, int index, float sr, float sg, float sb, float sa, float k)
{
    float* color = group->color + index * 4;
    if(group->knockout) {
        const float* backdrop = group->backdrop ? group->backdrop + index * 4 : NULL;
        const float ik = 1.f - k;
        const float ka = k - sa;
        color[0] = sr + ik * color[0] + ka * (backdrop ? backdrop[0] : 0.f);
        color[1] = sg + ik * color[1] + ka * (backdrop ? backdrop[1] : 0.f);
        color[2] = sb + ik * color[2] + ka * (backdrop ? backdrop[2] : 0.f);
        color[3] = sa + ik * color[3] + ka * (backdrop ? backdrop[3] : 0.f);
        group->alpha[index] = sa + ik * group->alpha[index];
    } else {
        const float ia = 1.f - sa;
        color[0] = sr + ia * color[0];
        color[1] = sg + ia * color[1];
        color[2] = sb + ia * color[2];
        color[3] = sa + ia * color[3];
        group->alpha[index] = sa + ia * group->alpha[index];
    }

    group->shape[index] = k + (1.f - k) * group->shape[index];
}

void plutovg_group_blend_object(plutovg_canvas_t* canvas, const plutovg_span_buffer_t* span_buffer)
{
    plutovg_group_t* group = canvas->group;
    if(canvas->group_temp == NULL)
        canvas->group_temp = plutovg_surface_create(canvas->surface->width, canvas->surface->height);
    plutovg_surface_t* temp = canvas->group_temp;
    memset(temp->data, 0, temp->height * temp->stride);

    plutovg_surface_t* target = canvas->surface;
    canvas->surface = temp;
    plutovg_blend_to_surface(canvas, span_buffer);
    canvas->surface = target;

    int count = span_buffer->spans.size;
    const plutovg_span_t* spans = span_buffer->spans.data;
    while(count--) {
        const uint32_t* src = (const uint32_t*)(temp->data + spans->y * temp->stride) + spans->x;
        const float k = spans->coverage / 255.f;
        int index = spans->y * group->width + spans->x;
        for(int x = 0; x < spans->len; ++x) {
            uint32_t p = src[x];
            float sr = plutovg_red(p) / 255.f;
            float sg = plutovg_green(p) / 255.f;
            float sb = plutovg_blue(p) / 255.f;
            float sa = plutovg_alpha(p) / 255.f;
            plutovg_group_composite_object(group, index + x, sr, sg, sb, sa, k);
        }

        ++spans;
    }
}

bool plutovg_canvas_end_group(plutovg_canvas_t* canvas)
{
    plutovg_group_t* group = canvas->group;
    if(group == NULL)
        return false;

    canvas->group_boundary = group->parent_boundary;
    while(canvas->state != group->base_state)
        plutovg_canvas_restore(canvas);
    plutovg_canvas_restore(canvas);

    plutovg_path_destroy(canvas->path);
    canvas->path = group->saved_path;
    canvas->group = group->parent;

    const int npixels = group->width * group->height;
    const float opacity = group->opacity;
    plutovg_group_t* parent = group->parent;
    for(int i = 0; i < npixels; ++i) {
        const float a = group->alpha[i] * opacity;
        const float k = group->shape[i];
        const float* backdrop = group->backdrop ? group->backdrop + i * 4 : NULL;
        const float* color = group->color + i * 4;
        const float ia = 1.f - group->alpha[i];
        float sr = (color[0] - ia * (backdrop ? backdrop[0] : 0.f)) * opacity;
        float sg = (color[1] - ia * (backdrop ? backdrop[1] : 0.f)) * opacity;
        float sb = (color[2] - ia * (backdrop ? backdrop[2] : 0.f)) * opacity;
        float sa = (color[3] - ia * (backdrop ? backdrop[3] : 0.f)) * opacity;
        if(parent) {
            plutovg_group_composite_object(parent, i, sr, sg, sb, sa, k);
        } else {
            if(a == 0.f && sr == 0.f && sg == 0.f && sb == 0.f)
                continue;
            plutovg_surface_t* surface = canvas->surface;
            uint32_t* dst = (uint32_t*)(surface->data + (i / group->width) * surface->stride) + (i % group->width);
            uint32_t p = *dst;
            float dr = plutovg_red(p) / 255.f;
            float dg = plutovg_green(p) / 255.f;
            float db = plutovg_blue(p) / 255.f;
            float da = plutovg_alpha(p) / 255.f;
            const float ia2 = 1.f - a;
            uint32_t r = (uint32_t)lroundf(plutovg_clamp(sr + ia2 * dr, 0.f, 1.f) * 255.f);
            uint32_t g = (uint32_t)lroundf(plutovg_clamp(sg + ia2 * dg, 0.f, 1.f) * 255.f);
            uint32_t b = (uint32_t)lroundf(plutovg_clamp(sb + ia2 * db, 0.f, 1.f) * 255.f);
            uint32_t al = (uint32_t)lroundf(plutovg_clamp(sa + ia2 * da, 0.f, 1.f) * 255.f);
            *dst = (al << 24) | (r << 16) | (g << 8) | b;
        }
    }

    free(group->color);
    free(group->backdrop);
    free(group->alpha);
    free(group->shape);
    free(group);
    return true;
}
