#pragma once

#include "buffer.h"
#include "program.h"
#include "framebuffer.h"

#include "math/utility.h"
#include "math/rectangle.h"

#include "detail/test_member.h"
#include "detail/tuple_helper.h"

#include <cassert>

struct Renderer
{
    /* rasterizer options */
    struct Options
    {
        Rectf viewport;
        bool culling;
        bool wireframe;
    };


    Renderer(unsigned int width, unsigned int height);

    DefaultFramebuffer& framebuffer();
    Options& options();



    template<typename Vertex, typename Varying, typename Uniforms>
    void draw(const Program<Vertex, Varying, Uniforms>& program, const struct Buffer<Vertex>& buffer)
    {
        draw(program, buffer, m_framebuffer, m_options);
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename Indx>
    void draw(const Program<Vertex, Varying, Uniforms>& program, const struct BufferIndexed<Vertex, Indx>& buffer)
    {
        draw(program, buffer, m_framebuffer, m_options);
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename... Targets>
    void draw(const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, const struct Buffer<Vertex>& buffer, Framebuffer<Targets...>& fb)
    {
        draw(program, buffer, fb, m_options);
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename Indx, typename... Targets>
    void draw(const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, const struct BufferIndexed<Vertex, Indx>& buffer, Framebuffer<Targets...>& fb)
    {
        draw(program, buffer, fb, m_options);
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename... Targets>
    void draw(const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, const struct Buffer<Vertex>& buffer, Framebuffer<Targets...>& fb, const Options& options)
    {
        assert(program.m_vertShader);
        assert(program.m_fragShader || program.m_fragShaderDifferential);

        std::vector<Varying> pipeline_data(buffer.vertices.size());
        process_vertices(buffer.vertices, pipeline_data, program, options);

        switch(buffer.primitive)
        {
        case ePrimitive::TRIANGLES: options.wireframe ? draw_triangles_wireframe(pipeline_data, program, fb, options)
                                                      : draw_triangles(pipeline_data, program, fb, options);
            break;
        case ePrimitive::LINES: draw_lines(pipeline_data, program, fb, options);
            break;
        default: break;
        }
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename Indx, typename... Targets>
    void draw(const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, const struct BufferIndexed<Vertex, Indx>& buffer, Framebuffer<Targets...>& fb, const Options& options)
    {
        assert(program.m_vertShader);
        assert(program.m_fragShader || program.m_fragShaderDifferential);

        std::vector<Varying> pipeline_data(buffer.vertices.size());
        process_vertices(buffer.vertices, pipeline_data, program, options);

        switch(buffer.primitive)
        {
        case ePrimitive::TRIANGLES: options.wireframe ? draw_triangles_wireframe(pipeline_data, buffer.indices, program, fb, options)
                                                      : draw_triangles(pipeline_data, buffer.indices, program, fb, options);
            break;
        case ePrimitive::LINES: draw_lines(pipeline_data, buffer.indices, program, fb, options);
            break;
        default: break;
        }
    }


private:
    template<typename Vertex, typename Varying, typename Uniforms, typename... Targets>
    void process_vertices(const std::vector<Vertex>& vertices, std::vector<Varying>& out, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, const Options& options)
    {
        for(unsigned int i = 0; i < vertices.size(); i++)
        {
            program.m_vertShader(program.m_uniforms, vertices[i], out[i]);
            post_process_vertices(out[i], options);
        }
    }

    template<typename Varying>
    void post_process_vertices(Varying& out, const Options& options)
    {
        // perspective divide
        out.position.w = 1.0f / out.position.w;
        out.position.x *= out.position.w;
        out.position.y *= out.position.w;
        out.position.z *= out.position.w;

        // screen space (viewport mapping)
        out.position.x = options.viewport.min.x + (out.position.x + 1.0f) / 2.0f * (options.viewport.max.x - options.viewport.min.x);
        out.position.y = options.viewport.min.y + (out.position.y + 1.0f) / 2.0f * (options.viewport.max.y - options.viewport.min.y);
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename... Targets>
    void draw_triangles(const std::vector<Varying>& in, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, Framebuffer<Targets...>& fb, const Options& options)
    {
        for(unsigned int i = 0; i < in.size() / 3; i++)
        {
            draw_triangle(in[i*3 + 0], in[i*3 + 1], in[i*3 + 2], program, fb, options);
        }
    }

    template<typename Vertex, typename Varying, typename Uniforms,  typename... Targets>
    void draw_triangles_wireframe(const std::vector<Varying>& in, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, Framebuffer<Targets...>& fb, const Options& options)
    {
        for(unsigned int i = 0; i < in.size() / 3; i++)
        {
            draw_line(in[i*3 + 0], in[i*3 + 1], program, fb, options);
            draw_line(in[i*3 + 1], in[i*3 + 2], program, fb, options);
            draw_line(in[i*3 + 2], in[i*3 + 0], program, fb, options);
        }
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename Indx,  typename... Targets>
    void draw_triangles(const std::vector<Varying>& in, const std::vector<Indx>& indices, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, Framebuffer<Targets...>& fb, const Options& options)
    {
        for(unsigned int i = 0; i < indices.size() / 3; i++)
        {
            draw_triangle(in[ indices[i*3 + 0] ], in[ indices[i*3 + 1] ], in[ indices[i*3 + 2] ], program, fb, options);
        }
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename Indx,  typename... Targets>
    void draw_triangles_wireframe(const std::vector<Varying>& in, const std::vector<Indx>& indices, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, Framebuffer<Targets...>& fb, const Options& options)
    {
        for(unsigned int i = 0; i < indices.size() / 3; i++)
        {
            draw_line(in[ indices[i*3 + 0] ], in[ indices[i*3 + 1] ], program, fb, options);
            draw_line(in[ indices[i*3 + 1] ], in[ indices[i*3 + 2] ], program, fb, options);
            draw_line(in[ indices[i*3 + 2] ], in[ indices[i*3 + 0] ], program, fb, options);
        }
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename... Targets>
    void draw_triangle(const Varying& v_0, const Varying& v_1, const Varying& v_2, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, Framebuffer<Targets...>& fb, const Options& options)
    {
        if(options.culling)
        {
            auto normal = cross(Vec3(v_1.position) - Vec3(v_0.position), Vec3(v_2.position) - Vec3(v_0.position));
            if(normal.z < 0.0f) return;
        }

        Recti bbox(v_0.position, v_1.position, v_2.position);
        bbox.clamp(options.viewport, 0, -1);

        for(int x = bbox.min.x; x <= bbox.max.x; x++)
        {
            for(int y = bbox.min.y; y <= bbox.max.y; y++)
            {
                Vec2 fragCoord = Vec2(x + 0.5f, y + 0.5f);
                auto bc = barycentric(Vec2(v_0.position), Vec2(v_1.position), Vec2(v_2.position), fragCoord);
                if(bc.x < 0 || bc.y < 0 || bc.z < 0 || std::isnan(bc.x)) continue;

                /* linear interpolate in screen space */
                float w = bc.x * v_0.position.w + bc.y * v_1.position.w + bc.z * v_2.position.w;
                float z = bc.x * v_0.position.z + bc.y * v_1.position.z + bc.z * v_2.position.z;
                z = z * 0.5f + 0.5f;

                /* TODO: clipping should happen earlier */
                if(0.0f > z || z > 1.0f) continue;

                /* early depth test */
                if constexpr (Framebuffer<Targets...>::has_depth)
                {
                    auto& depth = fb.depth()(x, y);
                    if(z > depth) continue;
                    depth = z;
                }

                /* perspective correction of barycentric coordinates */
                bc.x = 1.0f / w * bc.x * v_0.position.w;
                bc.y = 1.0f / w * bc.y * v_1.position.w;
                bc.z = 1.0f / w * bc.z * v_2.position.w;

                /* interpolate fragment data */
                Varying inter;
                interpolate_frag_data(bc, v_0, v_1, v_2, inter);

                /* screen-space derivatives of the interpolated attributes, via
                 * the true derivative of the perspective quotients. The per-
                 * pixel barycentrics are affine in fragment position, so their
                 * gradients are constant over the triangle. */
                Varying inter_dx, inter_dy;
                const bool want_derivatives = static_cast<bool>(program.m_fragShaderDifferential);
                if(want_derivatives)
                {
                    Vec3 dbc_dx, dbc_dy;
                    perspective_barycentric_gradients(v_0.position, v_1.position, v_2.position,
                                                      fragCoord.x, fragCoord.y, dbc_dx, dbc_dy);
                    interpolate_frag_data(dbc_dx, v_0, v_1, v_2, inter_dx);
                    interpolate_frag_data(dbc_dy, v_0, v_1, v_2, inter_dy);
                }

                /* call fragment shader; the differential entry takes priority
                 * when both are installed */
                if constexpr (std::is_same_v<Framebuffer<Targets...>, DefaultFramebuffer>)
                {
                    Vec4 fragColor(0, 0, 0, 0);
                    if(want_derivatives)
                        program.m_fragShaderDifferential(program.m_uniforms, inter, inter_dx, inter_dy, fragColor);
                    else
                        program.m_fragShader(program.m_uniforms, inter, fragColor);

                    fb.color()(x, y) = RGBA8( max( min(fragColor, 1.0), 0.0) * 255 );
                }
                else
                {
                    auto targets = fb.targets(x, y);
                    if(want_derivatives)
                        program.m_fragShaderDifferential(program.m_uniforms, inter, inter_dx, inter_dy, targets);
                    else
                        program.m_fragShader(program.m_uniforms, inter, targets);
                }
            }
        }
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename... Targets>
    void draw_lines(const std::vector<Varying>& in, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, Framebuffer<Targets...>& fb, const Options& options)
    {
        for(unsigned int i = 0; i < in.size() / 2; i++)
        {
            draw_line(in[i*2 + 0], in[i*2 + 1], program, fb, options);
        }
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename Indx, typename... Targets>
    void draw_lines(const std::vector<Varying>& in, const std::vector<Indx>& indices, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, Framebuffer<Targets...>& fb, const Options& options)
    {
        for(unsigned int i = 0; i < indices.size() / 2; i++)
        {
            draw_line(in[ indices[i*2 + 0] ], in[ indices[i*2 + 1] ], program, fb, options);
        }
    }

    template<typename Vertex, typename Varying, typename Uniforms, typename... Targets>
    void draw_line(const Varying& v_0, const Varying& v_1, const Program<Vertex, Varying, Uniforms, Framebuffer<Targets...>>& program, Framebuffer<Targets...>& fb, const Options& options)
    {
        /* clamp to viewport */
        auto v0 = clamp(options.viewport, Vec2(v_0.position), 0.0f, -1.0f);
        auto v1 = clamp(options.viewport, Vec2(v_1.position), 0.0f, -1.0f);

        /* rasterize line and iterate fragments */
        Vec2i r0 = v0;
        Vec2i r1 = v1;

        Vec2i step( r0.x < r1.x ? 1 : -1, r0.y < r1.y ? 1 : -1 );
        Vec2i delta( std::abs(r1.x - r0.x), -std::abs(r1.y - r0.y) );
        int err = delta.x + delta.y;
        int err2 = 2 * err;

        for(;r0 != r1; err2 = 2 * err)
        {
            Vec2i pixelCoord = r0;

            /* step to next fragment position */
            if(err2 > delta.y) { err += delta.y; r0.x += step.x; }
            if(err2 < delta.x) { err += delta.x; r0.y += step.y; }

            /* linear interpolate in screen space */
            Vec2 fragCoord = Vec2(pixelCoord.x + 0.5f, pixelCoord.y + 0.5f);
            auto ic = linear(Vec2(v_0.position), Vec2(v_1.position), fragCoord);

            float w = ic.x * v_0.position.w + ic.y * v_1.position.w;
            float z = ic.x * v_0.position.z + ic.y * v_1.position.z;
            z = z * 0.5f + 0.5f;

            /* TODO: clipping should happen earlier */
            if(0.0f > z || z > 1.0f) continue;

            /* early depth test */
            if constexpr (Framebuffer<Targets...>::has_depth)
            {
                auto& depth = fb.depth()(pixelCoord.x, pixelCoord.y);
                if(z > depth) continue;
                depth = z;
            }

            /* perspective correction of linear coordinates */
            ic.x = 1.0f / w * ic.x * v_0.position.w;
            ic.y = 1.0f / w * ic.y * v_1.position.w;

            /* interpolate fragment data */
            Varying inter;
            interpolate_frag_data(ic, v_0, v_1, inter);

            /* Line primitives have no well-defined screen-space derivative
             * here: report zero dx/dy so the differential entry remains
             * usable without inventing a footprint from neighbouring
             * fragments. */
            const bool want_derivatives = static_cast<bool>(program.m_fragShaderDifferential);
            Varying inter_dx, inter_dy;
            if(want_derivatives)
            {
                inter_dx = Varying();
                inter_dy = Varying();
            }

            /* call fragment shader; the differential entry takes priority */
            if constexpr (std::is_same_v<Framebuffer<Targets...>, DefaultFramebuffer>)
            {
                Vec4 fragColor(0, 0, 0, 0);
                if(want_derivatives)
                    program.m_fragShaderDifferential(program.m_uniforms, inter, inter_dx, inter_dy, fragColor);
                else
                    program.m_fragShader(program.m_uniforms, inter, fragColor);

                fb.color()(pixelCoord.x, pixelCoord.y) = RGBA8( max( min(fragColor, 1.0), 0.0) * 255 );
            }
            else
            {
                auto targets = fb.targets(pixelCoord.x, pixelCoord.y);
                if(want_derivatives)
                    program.m_fragShaderDifferential(program.m_uniforms, inter, inter_dx, inter_dy, targets);
                else
                    program.m_fragShader(program.m_uniforms, inter, targets);
            }
        }
    }

    /* Gradients of the perspective-corrected barycentric coordinates with
     * respect to screen x and y, evaluated at the fragment position px,py.
     *
     * The unprojected screen barycentrics l_i are affine in pixel position:
     *   v_0 = p1 - p0, v_1 = p2 - p0
     *   D  = v_0.x v_1.y - v_1.x v_0.y
     *   l_1 = ( (p-p0).x v_1.y - v_1.x (p-p0).y ) / D
     *   l_2 = ( v_0.x (p-p0).y - (p-p0).x v_0.y ) / D
     *   l_0 = 1 - l_1 - l_2
     * so dl_1/dx = v_1.y/D, dl_1/dy = -v_1.x/D,
     *    dl_2/dx = -v_0.y/D, dl_2/dy = v_0.x/D, and dl_0 is minus their sum.
     *
     * With clip reciprocals w_i = 1/w_clip_i and S = sum_j l_j w_j, the
     * perspective-corrected coordinates are b_i = l_i w_i / S. Writing
     * L = sum_j w_j grad(l_j).d, the chain rule gives, along direction d:
     *   grad(b_i).d = [ w_i grad(l_i).d - b_i L ] / S
     * with L = sum_j w_j grad(l_j).d. This is the real quotient derivative
     * of b_i = l_i w_i / S; no neighbouring-fragment values are involved. */
    void perspective_barycentric_gradients(const Vec4& p0, const Vec4& p1, const Vec4& p2,
                                           float px, float py,
                                           Vec3& out_dx, Vec3& out_dy)
    {
        const float v0x = p1.x - p0.x, v0y = p1.y - p0.y;
        const float v1x = p2.x - p0.x, v1y = p2.y - p0.y;
        const float D = v0x * v1y - v1x * v0y;
        if(D == 0.0f)
        {
            out_dx = Vec3(0.0f);
            out_dy = Vec3(0.0f);
            return;
        }

        /* unprojected barycentrics at this fragment */
        const float rx = px - p0.x, ry = py - p0.y;
        const float l1 = (rx * v1y - v1x * ry) / D;
        const float l2 = (v0x * ry - rx * v0y) / D;
        const float l0 = 1.0f - l1 - l2;
        const Vec3 l(l0, l1, l2);

        const float w0 = p0.w, w1 = p1.w, w2 = p2.w; /* 1/w_clip */
        const float S = l0 * w0 + l1 * w1 + l2 * w2;
        if(S == 0.0f)
        {
            out_dx = Vec3(0.0f);
            out_dy = Vec3(0.0f);
            return;
        }

        /* derivatives of the unprojected barycentrics */
        const Vec3 dl_dx(-(v1y / D - v0y / D), v1y / D, -v0y / D);
        const Vec3 dl_dy(-(-v1x / D + v0x / D), -v1x / D, v0x / D);

        const Vec3 b(l0 * w0 / S, l1 * w1 / S, l2 * w2 / S); /* perspective-corrected */

        const float L_dx = w0 * dl_dx.x + w1 * dl_dx.y + w2 * dl_dx.z;
        const float L_dy = w0 * dl_dy.x + w1 * dl_dy.y + w2 * dl_dy.z;

        out_dx = Vec3((w0 * dl_dx.x - b.x * L_dx) / S,
                      (w1 * dl_dx.y - b.y * L_dx) / S,
                      (w2 * dl_dx.z - b.z * L_dx) / S);
        out_dy = Vec3((w0 * dl_dy.x - b.x * L_dy) / S,
                      (w1 * dl_dy.y - b.y * L_dy) / S,
                      (w2 * dl_dy.z - b.z * L_dy) / S);
    }

    template<typename Varying>
    void interpolate_frag_data(const Vec3& bc, const Varying& v_0, const Varying& v_1, const Varying& v_2, Varying& result)
    {
        #define VARYING(...) decltype(std::tie( __VA_ARGS__ )) _reflect = std::tie( __VA_ARGS__ );

        auto interpolate = [bc](const auto& x0, const auto& x1, const auto& x2, auto& res)
        {
            res = bc.x * x0 + bc.y * x1 + bc.z * x2;
        };

        detail::tuple_iter(interpolate, v_0._reflect, v_1._reflect, v_2._reflect, result._reflect);
    }

    template<typename Varying>
    void interpolate_frag_data(const Vec2& ic, const Varying& v_0, const Varying& v_1, Varying& result)
    {
        auto interpolate = [ic](const auto& x0, const auto& x1, auto& res)
        {
            res = ic.x * x0 + ic.y * x1;
        };

        detail::tuple_iter(interpolate, v_0._reflect, v_1._reflect, result._reflect);
    }

private:
    DefaultFramebuffer m_framebuffer;
    Options m_options;
};
