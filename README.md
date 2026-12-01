HLSLParser
==========

This is a fork of [Unknownworld's hlslparser](https://github.com/unknownworlds/hlslparser) adapted to our needs in [The Witness](http://the-witness.net). We currently use it to translate pseudo-HLSL shaders (using the legacy D3D9 syntax) to HLSL10 and Metal Shading Language (MSL). There's also a GLSL translator available that we do not use yet, but that is being maintained by community contributions.

The HLSL parser has been extended with many HLSL10 features, but retaining the original HLSL C-based syntax.

For example, the following functions in our HLSL dialect:

```C
float tex2Dcmp(sampler2DShadow s, float3 texcoord_comparevalue);
float4 tex2DMSfetch(sampler2DMS s, int2 texcoord, int sample);
int2 tex2Dsize(sampler2D s);
```

Are equivalent to these methods in HLSL10:

```C++
float Texture2D::SampleCmp(SamplerComparisonState s, float2 texcoord, float comparevalue);
float4 Texture2DMS<float4>::Load(int2 texcoord, int sample);
void Texture2D<float4>::GetDimensions(out uint w, out uint h);
```



Here are the original release notes:


> HLSL Parser and GLSL code generator
>
> This is the code we used in Natural Selection 2 to convert HLSL shader code to
GLSL for use with OpenGL. The code is pulled from a larger codebase and has some
dependencies which have been replaced with stubs. These dependencies are all very
basic (array classes, memory allocators, etc.) so replacing them with our own
equivalent should be simple if you want to use this code.
>
> The parser is designed to work with HLSL code written in the legacy Direct3D 9
style (e.g. D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY should be used with D3D11).
The parser works with cbuffers for uniforms, so in addition to generating GLSL,
there is a class provided for generating D3D9-compatible HLSL which doesn't
support cbuffers. The GLSL code requires version 3.1 for support of uniform blocks.
The parser is designed to catch all errors and generate "clean" GLSL which can
then be compiled without any errors.
>
> The HLSL parsing is done though a basic recursive descent parser coded by hand
rather than using a parser generator. We believe makes the code easier to
understand and work with.
>
> To get consistent results from Direct3D and OpenGL, our engine renders in OpenGL
"upside down". This is automatically added into the generated GLSL vertex shaders.
>
> Although this code was written specifically for our use, we hope that it may be
useful as an educational tool or a base for someone who wants to do something
similar.


Output-component slicing (`src/HLSLComponentSlice.h/.cpp`)
==========================================================

The fragment translator can be asked to keep only selected return components
instead of translating a whole material. `GenerateOutputSlice` performs a
demand-driven value-flow slice on the typed AST (identity-based bindings,
component masks through constructors/swizzles/arithmetic, loop back-edge fixed
point with break/continue/early-return, per-context helper specialization
for return and `out`/`inout` components, and preservation of every observable
side effect in its original branch/loop position). It builds an independent
sliced tree with its own string pool, so the source tree is never modified,
then emits re-parseable legacy HLSL and fragment GLSL (GLSLGenerator,
`Version_140`) through the existing production generators.

```cpp
#include "HLSLComponentSlice.h"

M4::Allocator allocator;
M4::HLSLTree tree(&allocator);
M4::HLSLParser parser(&allocator, "material.hlsl", source.data(), source.size());
parser.Parse(&tree);

M4::SliceRequest request;
request.entry = "main";
request.returnMask = 1;          // bit 0 = x, 1 = y, 2 = z, 3 = w; scalar uses bit 0

M4::SliceResult result;          // result.hlsl / result.glsl / result.error
bool ok = M4::GenerateOutputSlice(&tree, request, result);
// result.removedStatements     - source local declaration / expression-statement
//                                identities with no emitted counterpart
// result.specializedFunctions  - emitted non-entry helper versions
```

`returnMask` must be non-zero and must not name a component beyond the entry
return width (`float`/`float2`/`float3`/`float4`). On failure the result
strings and counters are cleared and `error` contains the source location
and reason (null tree, missing entry, illegal mask, or a reachable
unsupported construct). Unreachable unsupported top-level declarations do not
fail the request.

Supported subset: `float`/`float2`/`float3`/`float4` (and `half*`),
`bool`/`int` scalar control values; ordinary local/global variables;
constructors, scalar broadcast and xyzw/rgba swizzle reads plus non-overlapping
local swizzle writes; `+ - * /`, comparisons, short-circuit `&&`/`||`,
conditional expressions, plain and compound assignment; `if/else`, `for`,
`break`/`continue`, early `return`, `discard`; non-recursive user helpers
including real overloads and `in`/`out`/`inout` scalar/vector parameters.
Arrays, structs, matrices, resource objects, built-in calls, recursion and
global initializer side effects are rejected when reachable. No algebraic
simplification or constant folding is required.

Verification
------------

* `bash task_support/run.sh target` — compiles the new production sources,
  runs the fixed `task_support/api_consumer.cpp` slice API check, builds and
  executes the generated GLSL through `task_support/glsl_bridge.cpp`, builds
  and runs `checks/slice_target.cpp` (registered `valueflow`, `calls` and
  `compat` groups via `task_support/check.h`; the checks compile a limited C++
  adapter for the production GLSL and compare selected components,
  write/discard ordering, out/inout results, overloads and the HLSL
  round-trip), builds and runs `examples/output_slice.cpp`, and finally runs
  the ordinary translation baseline. No GPU or shader SDK is needed.
* `bash task_support/run.sh baseline` — the original parse/PruneTree/GLSL
  baseline flow.

The example `examples/output_slice.cpp` takes an output directory and writes
`before.glsl` (full translation), `after.glsl` and `after.hlsl` (sliced
output) and `stats.txt` (real removed/specialized counts). It is built and
run by `run.sh target`, or directly with the same C++17 command line used by
the script:

```sh
mkdir -p .task-build/example-output
c++ -std=c++17 -O1 -Isrc -I. -include src/HLSLComponentSlice.h \
    src/HLSLComponentSlice.cpp src/CodeWriter.cpp src/Engine.cpp \
    src/HLSLTokenizer.cpp src/HLSLParser.cpp src/HLSLTree.cpp \
    src/HLSLGenerator.cpp src/GLSLGenerator.cpp src/MSLGenerator.cpp \
    examples/output_slice.cpp -o .task-build/example
.task-build/example .task-build/example-output
```
