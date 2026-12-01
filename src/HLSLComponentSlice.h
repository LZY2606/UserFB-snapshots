#ifndef HLSL_COMPONENT_SLICE_H
#define HLSL_COMPONENT_SLICE_H

#include "HLSLTree.h"

#include <string>

namespace M4
{

/**
 * Request for output-component slicing of an already parsed HLSL tree.
 *
 * entry       - name of the fragment entry function (e.g. "main").
 * returnMask  - bit c selects output component c (bit 0 = x, 1 = y,
 *               2 = z, 3 = w). A scalar return uses bit 0. The mask must be
 *               non-zero and must not name a component beyond the width of
 *               the entry return type.
 */
struct SliceRequest
{
    std::string entry;
    unsigned    returnMask = 15;
};

/**
 * Result of GenerateOutputSlice.
 *
 * hlsl                  - sliced legacy HLSL text that can be parsed again by
 *                         HLSLParser (the sliced tree is built independently
 *                         from the source tree).
 * glsl                  - fragment GLSL (GLSLGenerator, Version_140) produced
 *                         from the sliced typed AST.
 * error                 - empty on success; on failure contains the source
 *                         location and reason.
 * removedStatements     - source local declaration / expression statement
 *                         identities that have no executed counterpart in any
 *                         emitted reachable version.
 * specializedFunctions  - number of emitted non-entry helper versions
 *                         (one per demanded value/output context).
 */
struct SliceResult
{
    std::string hlsl;
    std::string glsl;
    std::string error;
    size_t      removedStatements      = 0;
    size_t      specializedFunctions   = 0;
};

/**
 * Slices source according to request by following the value flow of the
 * selected entry return components together with all observable side
 * effects, then regenerates HLSL and GLSL from an independent rewritten
 * tree. The source tree is never modified: on success or failure its nodes,
 * links, bindings, semantics and hidden flags stay as they were.
 *
 * Returns false (and clears hlsl/glsl and the counters, filling error) when
 * the request is invalid or a reachable construct/type is not supported.
 * Unreachable unsupported top-level declarations do not cause failure.
 */
bool GenerateOutputSlice(HLSLTree* source, const SliceRequest& request, SliceResult& result);

} // namespace M4

#endif // HLSL_COMPONENT_SLICE_H
