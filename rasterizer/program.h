#pragma once

#include "detail/test_member.h"

#include "math/vector4.h"

#include "framebuffer.h"

#include <functional>

template<typename Vertex, typename Varying, typename Uniforms, typename FrameTargets = DefaultFramebuffer>
struct Program
{
    static_assert (detail::has_member<Varying>::position::value, "Output of Vertex Stage needs Vec4 position!");
    static_assert (detail::has_member<Varying>::_reflect::value, "Output of Vertex Stage needs interpolated positional values. Did you forget to set VARYING(position) macro? ");


    using VertexShader = std::function< void (const Uniforms& uniforms, const Vertex& in, Varying& out) >;

    using FragmentShader = std::conditional_t<std::is_same_v<DefaultFramebuffer, FrameTargets>,
    std::function< void (const Uniforms& uniforms, const Varying& in, Vec4& out) >,
    std::function< void (const Uniforms& uniforms, const Varying& in, typename FrameTargets::TargetFragments& out) >>;

    /*
     * Fragment entry point receiving the screen-space differentials of the
     * interpolated varyings (`dx`, `dy`: the change of each varying across one
     * pixel in x / y, after perspective-correct interpolation). The output
     * argument is the same as for the plain fragment shader.
     */
    using FragmentDifferentialShader = std::conditional_t<std::is_same_v<DefaultFramebuffer, FrameTargets>,
    std::function< void (const Uniforms& uniforms, const Varying& in, const Varying& dx, const Varying& dy, Vec4& out) >,
    std::function< void (const Uniforms& uniforms, const Varying& in, const Varying& dx, const Varying& dy, typename FrameTargets::TargetFragments& out) >>;


    void onVertex(const VertexShader& shader) { m_vertShader = shader; }
    void onFragment(const FragmentShader& shader) { m_fragShader = shader; }
    void onFragmentDifferential(const FragmentDifferentialShader& shader) { m_fragShaderDifferential = shader; }
    Uniforms& uniforms() { return m_uniforms; }

private:
    VertexShader m_vertShader;
    FragmentShader m_fragShader;
    FragmentDifferentialShader m_fragShaderDifferential;
    Uniforms m_uniforms;

    friend struct Renderer;
};
