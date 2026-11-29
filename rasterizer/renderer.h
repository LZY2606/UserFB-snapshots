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

                /* Analytic screen-space derivatives of the perspective-correct
                 * interpolation. For the linear screen barycentrics l_j(p)
                 * (l_0 + l_1 + l_2 = 1) the corrected weights are
                 *   c_j = p_j / P,  p_j = l_j * q_j,  P = p_0 + p_1 + p_2,
                 * where q_j = 1/w_j is the stored (post-divide) position.w.
                 * With the constant gradients g_j = grad l_j,
                 *   dc_j = (q_j * g_j * P - p_j * (sum_k q_k * g_k)) / P^2.
                 * Interpolating with these weights gives an exact derivative,
                 * not a difference of neighbouring fragment attributes. */
                Varying inter_dx, inter_dy;
                if(program.m_fragShaderDifferential)
                {
                    const Vec2 p0 = Vec2(v_0.position), p1 = Vec2(v_1.position), p2 = Vec2(v_2.position);
                    const float det = (p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y);
                    const float inv_det = 1.0f / det;

                    /* dl_0/dp = ((p1.y - p2.y), (p2.x - p1.x)) / det, cyclic */
                    const Vec2 g0(inv_det * (p1.y - p2.y), inv_det * (p2.x - p1.x));
                    const Vec2 g1(inv_det * (p2.y - p0.y), inv_det * (p0.x - p2.x));
                    const Vec2 g2(inv_det * (p0.y - p1.y), inv_det * (p1.x - p0.x));

                    const float q0 = v_0.position.w, q1 = v_1.position.w, q2 = v_2.position.w;
                    const float P = w;

                    /* c_j = p_j / P with p_j = l_j q_j; quotient rule:
                     *   dc_j/dx = (q_j g_j P - p_j dP/dx) / P^2
                     *           = (q_j g_j - c_j dP/dx) / P,
                     * dP/dx = sum_k q_k g_k. */
                    auto derivative_weights = [&](int axis) -> Vec3
                    {
                        const float gx0 = axis == 0 ? g0.x : g0.y;
                        const float gx1 = axis == 0 ? g1.x : g1.y;
                        const float gx2 = axis == 0 ? g2.x : g2.y;
                        const float dP = q0 * gx0 + q1 * gx1 + q2 * gx2;
                        return Vec3((q0 * gx0 - bc.x * dP) / P,
                                    (q1 * gx1 - bc.y * dP) / P,
                                    (q2 * gx2 - bc.z * dP) / P);
                    };

                    interpolate_weighted(derivative_weights(0), v_0, v_1, v_2, inter_dx);
                    interpolate_weighted(derivative_weights(1), v_0, v_1, v_2, inter_dy);
                }

                /* call fragment shader, TODO: unecessary complicated to have two different function definitions? */
                if constexpr (std::is_same_v<Framebuffer<Targets...>, DefaultFramebuffer>)
                {
                    Vec4 fragColor(0, 0, 0, 0);
                    if(program.m_fragShaderDifferential)
                    {
                        program.m_fragShaderDifferential(program.m_uniforms, inter, inter_dx, inter_dy, fragColor);
                    }
                    else
                    {
                        program.m_fragShader(program.m_uniforms, inter, fragColor);
                    }

                    fb.color()(x, y) = RGBA8( max( min(fragColor, 1.0), 0.0) * 255 );
                }
                else
                {
                    auto targets = fb.targets(x, y);
                    if(program.m_fragShaderDifferential)
                    {
                        program.m_fragShaderDifferential(program.m_uniforms, inter, inter_dx, inter_dy, targets);
                    }
                    else
                    {
                        program.m_fragShader(program.m_uniforms, inter, targets);
                    }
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

            /* Line primitives have no screen-space area, so their footprint
             * differentials are identically zero. */
            Varying inter_dx, inter_dy;
            if(program.m_fragShaderDifferential)
            {
                inter_dx = Varying();
                inter_dy = Varying();
                zero_varyings(inter_dx);
                zero_varyings(inter_dy);
            }

            /* call fragment shader, TODO: unecessary complicated to have two different function definitions? */
            if constexpr (std::is_same_v<Framebuffer<Targets...>, DefaultFramebuffer>)
            {
                Vec4 fragColor(0, 0, 0, 0);
                if(program.m_fragShaderDifferential)
                {
                    program.m_fragShaderDifferential(program.m_uniforms, inter, inter_dx, inter_dy, fragColor);
                }
                else
                {
                    program.m_fragShader(program.m_uniforms, inter, fragColor);
                }

                fb.color()(pixelCoord.x, pixelCoord.y) = RGBA8( max( min(fragColor, 1.0), 0.0) * 255 );
            }
            else
            {
                auto targets = fb.targets(pixelCoord.x, pixelCoord.y);
                if(program.m_fragShaderDifferential)
                {
                    program.m_fragShaderDifferential(program.m_uniforms, inter, inter_dx, inter_dy, targets);
                }
                else
                {
                    program.m_fragShader(program.m_uniforms, inter, targets);
                }
            }
        }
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

    /* weighted sum with the same (possibly non-normalised) weights for every
     * interpolated member; used to form exact derivative coefficients */
    template<typename Varying>
    void interpolate_weighted(const Vec3& weights, const Varying& v_0, const Varying& v_1, const Varying& v_2, Varying& result)
    {
        #define VARYING(...) decltype(std::tie( __VA_ARGS__ )) _reflect = std::tie( __VA_ARGS__ );

        auto interpolate = [weights](const auto& x0, const auto& x1, const auto& x2, auto& res)
        {
            res = weights.x * x0 + weights.y * x1 + weights.z * x2;
        };

        detail::tuple_iter(interpolate, v_0._reflect, v_1._reflect, v_2._reflect, result._reflect);
    }

    /* set every interpolated member to a default (zero) value */
    template<typename Varying>
    void zero_varyings(Varying& result)
    {
        #define VARYING(...) decltype(std::tie( __VA_ARGS__ )) _reflect = std::tie( __VA_ARGS__ );

        auto zero = [](auto& res)
        {
            using Type = std::decay_t<decltype(res)>;
            res = Type{};
        };

        detail::tuple_iter(zero, result._reflect);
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
