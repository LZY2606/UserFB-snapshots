#!/usr/bin/env bash
set -euo pipefail
tool=$1
temp=$2
cat >"$temp/reference.hlsl" <<'HLSL'
float4 vs(float2 inputPosition : POSITION) : SV_Position {
    return float4(inputPosition, 0.0, 1.0);
}
float4 ps(float2 uv : TEXCOORD0) : SV_Target {
    return float4(uv, 0.0, 1.0);
}
HLSL
"$tool" -glsl -vs "$temp/reference.hlsl" vs >"$temp/vs.glsl"
"$tool" -glsl -fs "$temp/reference.hlsl" ps >"$temp/ps.glsl"
"$tool" -metal -vs "$temp/reference.hlsl" vs >"$temp/vs.metal"
"$tool" -metal -fs "$temp/reference.hlsl" ps >"$temp/ps.metal"
grep -q 'gl_Position' "$temp/vs.glsl"
grep -q 'void main' "$temp/ps.glsl"
grep -q 'vertex' "$temp/vs.metal"
grep -q 'fragment' "$temp/ps.metal"
printf 'BASELINE hlslparser vertex=glsl,metal fragment=glsl,metal\n'
