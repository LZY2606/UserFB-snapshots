//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#ifndef MATERIALX_GENGLSL_SENSITIVITY_H
#define MATERIALX_GENGLSL_SENSITIVITY_H

/// @file
/// Parameter sensitivity shader generation for GLSL.
///
/// GlslSensitivityGenerator drives the normal MaterialX shader graph and
/// implementation resolution to produce a pixel shader whose color is
///
///     vec4(originalValue, dValue/dParameter0, dValue/dParameter1, dValue/dParameter2)
///
/// together with a generated `mx_sensitivity` function containing analytic
/// reverse-mode pullback code.  Compound (nodegraph) implementations get one
/// reusable pullback function per distinct implementation.

#include <MaterialXGenGlsl/Export.h>

#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Library.h>

#include <MaterialXCore/Interface.h>
#include <MaterialXCore/Types.h>

MATERIALX_NAMESPACE_BEGIN

/// Result of a sensitivity shader generation request.
struct MX_GENGLSL_API SensitivityResult
{
    /// The generated shader.  Its pixel stage source contains the production
    /// GLSL prefix (uniform bindings, forward compound functions and library
    /// code) plus the generated `mx_sensitivity` entry point and pullback
    /// functions, and a `main` that writes `vec4(value, g0, g1, g2)`.
    ShaderPtr shader;

    /// The real bound uniform variable names for the requested parameters,
    /// in the same order as `parameterPaths`.  Missing gradient channels are
    /// written as zero inside the generated shader.
    StringVec parameterUniforms;

    /// Number of distinct compound (nodegraph) implementations for which a
    /// reusable reverse pullback function was emitted.
    size_t pullbackDefinitions = 0;

    /// Total number of static compound pullback call sites: one per compound
    /// node occurrence in the root sensitivity code plus one per compound
    /// node occurrence inside every emitted compound pullback body.  Ordinary
    /// forward compound calls are not counted.
    size_t pullbackCalls = 0;
};

/// Generator for parameter sensitivity (value plus analytic gradients) GLSL
/// shaders.  The normal ShaderGraph, implementation resolution, uniform
/// binding and GLSL emission chain are reused; only the sensitivity pullback
/// code and the pixel main are added.
class MX_GENGLSL_API GlslSensitivityGenerator
{
  public:
    /// Generate a sensitivity shader for the float output `root`.
    ///
    /// @param name The shader name.
    /// @param root The float output element to differentiate.
    /// @param parameterPaths One to three distinct `node/input` paths starting
    ///        at the document root.  Each path must name an unconnected float
    ///        input on a reachable top-level node; the uniform actually
    ///        published for that port is used as the independent variable.
    /// @param context The generation context, owned by the caller.  The
    ///        context and its options are not modified in a way that prevents
    ///        later requests from succeeding, including after a thrown error.
    /// @return The sensitivity result with the generated shader and metadata.
    /// @throws ExceptionShaderGenError for invalid paths, duplicate or
    ///        out-of-range parameters, connected or unreachable parameters,
    ///        recursive graphs, or unsupported nodes and type combinations.
    static SensitivityResult generate(const string& name,
                                      OutputPtr root,
                                      const StringVec& parameterPaths,
                                      GenContext& context);
};

MATERIALX_NAMESPACE_END

#endif
