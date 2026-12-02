//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#ifndef MATERIALX_GLSL_SENSITIVITY_H
#define MATERIALX_GLSL_SENSITIVITY_H

/// @file
/// Parameter sensitivity shader generation for the GLSL target.
///
/// GlslSensitivityGenerator builds on the production MaterialX shader graph,
/// implementation resolution, uniform binding and GLSL generation chain and
/// emits a single sensitivity shader for a float root output. The generated
/// pixel shader evaluates the original value together with the analytic
/// reverse-mode gradients of the root value with respect to one to three
/// published float parameters, packing the result as
/// ``vec4(value, gradient0, gradient1, gradient2)``.

#include <MaterialXGenGlsl/Export.h>

#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Shader.h>

#include <MaterialXCore/Document.h>

MATERIALX_NAMESPACE_BEGIN

/// Result of a sensitivity generation request.
struct MX_GENGLSL_API SensitivityResult
{
    /// The generated shader. Its pixel stage source contains and calls
    /// the ``mx_sensitivity`` entry function and its pixel output block
    /// contains the single ``vec4`` result output.
    ShaderPtr shader;

    /// Real GLSL uniform binding names for the requested parameter paths,
    /// in the exact request order. Missing gradient channels are emitted as
    /// zero by the generated shader.
    StringVec parameterUniforms;

    /// Number of distinct compound (nodegraph implementation) reverse
    /// pullback functions emitted.
    size_t pullbackDefinitions = 0;

    /// Total number of static compound pullback call sites in the root
    /// reverse code and inside every emitted compound reverse function
    /// body. Ordinary forward calls are not counted.
    size_t pullbackCalls = 0;
};

/// Generator producing a sensitivity shader with analytic adjoints.
///
/// The ordinary GlslShaderGenerator::generate path is used to construct and
/// resolve the real ShaderGraph and the public uniform bindings; the
/// sensitivity generator then walks that graph and emits deterministic GLSL
/// forward and reverse code. Compound nodegraph implementations are handled
/// through one reusable pullback function per distinct implementation, with
/// per-call primal and adjoint state.
class MX_GENGLSL_API GlslSensitivityGenerator
{
  public:
    /// Generate a sensitivity shader for the float output @p root.
    ///
    /// @param name Name for the generated shader.
    /// @param root Float output element to evaluate and differentiate.
    /// @param parameterPaths One to three distinct document-rooted
    ///        ``node/input`` paths selecting unconnected float inputs on
    ///        reachable top-level nodes. The actual published uniform of
    ///        each input is used as an independent variable.
    /// @param context Generation context carrying the GLSL shader generator,
    ///        search paths, options and implementation cache.
    /// @return The generated shader together with parameter binding names
    ///         and pullback definition/call counts.
    /// @throws ExceptionShaderGenError if a parameter is invalid, the graph
    ///         uses an unsupported node or type, or a compound implementation
    ///         is recursive.
    static SensitivityResult generate(const string& name,
                                      OutputPtr root,
                                      const StringVec& parameterPaths,
                                      GenContext& context);
};

MATERIALX_NAMESPACE_END

#endif
