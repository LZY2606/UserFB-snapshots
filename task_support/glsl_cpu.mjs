import fs from 'node:fs';import path from 'node:path';import cp from 'node:child_process';

/*
 * Bounded GLSL -> C++17 execution bridge.
 *
 * It only supplies type scaffolding (scalars, vec2/3/4, mat2/3/4, fixed
 * arrays, gl_FragColor) and strips parameter direction keywords. Every
 * expression and every function body is taken verbatim from the generated
 * shader source; the bridge never reimplements shader logic.
 */
const PREAMBLE = `
#include <cmath>
#include <cstdio>
#include <cstdint>

using int_t = int;

struct vec2 {
  float x, y;
  vec2(): x(0.0f), y(0.0f) {}
  vec2(float s): x(s), y(s) {}
  vec2(float a, float b): x(a), y(b) {}
  float& operator[](int i){ return (&x)[i]; }
  float  operator[](int i) const { return (&x)[i]; }
};
struct vec3 {
  float x, y, z;
  vec3(): x(0.0f), y(0.0f), z(0.0f) {}
  vec3(float s): x(s), y(s), z(s) {}
  vec3(float a, float b, float c): x(a), y(b), z(c) {}
  vec3(const vec2& v, float c): x(v.x), y(v.y), z(c) {}
  float& operator[](int i){ return (&x)[i]; }
  float  operator[](int i) const { return (&x)[i]; }
};
struct vec4 {
  float x, y, z, w;
  vec4(): x(0.0f), y(0.0f), z(0.0f), w(0.0f) {}
  vec4(float s): x(s), y(s), z(s), w(s) {}
  vec4(float a, float b, float c, float d): x(a), y(b), z(c), w(d) {}
  vec4(float a, const vec3& v): x(a), y(v.x), z(v.y), w(v.z) {}
  vec4(const vec3& v, float a): x(v.x), y(v.y), z(v.z), w(a) {}
  vec4(const vec2& a, const vec2& b): x(a.x), y(a.y), z(b.x), w(b.y) {}
  float& operator[](int i){ return (&x)[i]; }
  float  operator[](int i) const { return (&x)[i]; }
};

static vec2 operator+(const vec2& a, const vec2& b){ return vec2(a.x+b.x,a.y+b.y); }
static vec2 operator-(const vec2& a, const vec2& b){ return vec2(a.x-b.x,a.y-b.y); }
static vec2 operator*(const vec2& a, float s){ return vec2(a.x*s,a.y*s); }
static vec2 operator*(float s, const vec2& a){ return a*s; }
static vec2 operator*(const vec2& a, const vec2& b){ return vec2(a.x*b.x,a.y*b.y); }
static vec3 operator+(const vec3& a, const vec3& b){ return vec3(a.x+b.x,a.y+b.y,a.z+b.z); }
static vec3 operator-(const vec3& a, const vec3& b){ return vec3(a.x-b.x,a.y-b.y,a.z-b.z); }
static vec3 operator*(const vec3& a, float s){ return vec3(a.x*s,a.y*s,a.z*s); }
static vec3 operator*(float s, const vec3& a){ return a*s; }
static vec3 operator*(const vec3& a, const vec3& b){ return vec3(a.x*b.x,a.y*b.y,a.z*b.z); }
static vec4 operator+(const vec4& a, const vec4& b){ return vec4(a.x+b.x,a.y+b.y,a.z+b.z,a.w+b.w); }
static vec4 operator-(const vec4& a, const vec4& b){ return vec4(a.x-b.x,a.y-b.y,a.z-b.z,a.w-b.w); }
static vec4 operator*(const vec4& a, float s){ return vec4(a.x*s,a.y*s,a.z*s,a.w*s); }
static vec4 operator*(float s, const vec4& a){ return a*s; }

// Minimal column-major matrices: enough to declare, default-initialize and
// apply generated expressions. Identity by default.
template<int N> struct matn {
  float m[N*N];
  matn(){ for(int i=0;i<N*N;++i) m[i]=0.0f; for(int i=0;i<N;++i) m[i*N+i]=1.0f; }
  matn(float s){ for(int i=0;i<N*N;++i) m[i]=0.0f; for(int i=0;i<N;++i) m[i*N+i]=s; }
  float& operator[](int i){ return m[i]; }
  float  operator[](int i) const { return m[i]; }
};
using mat2 = matn<2>;
using mat3 = matn<3>;
using mat4 = matn<4>;

// Fixed-size array whose element type AND length are part of the C++ type, so
// functions that differ only in GLSL array length remain distinct overloads
// (native C++ array parameters would decay to pointers and collapse them).
template<typename T, int N> struct garr {
  T d[N];
  garr(){ for(int i=0;i<N;++i) d[i]=T(); }
  T& operator[](int i){ return d[i]; }
  const T& operator[](int i) const { return d[i]; }
};
static vec2 operator*(const mat2& M, const vec2& v){
  return vec2(M[0]*v.x+M[2]*v.y, M[1]*v.x+M[3]*v.y);
}
static vec3 operator*(const mat3& M, const vec3& v){
  return vec3(M[0]*v.x+M[3]*v.y+M[6]*v.z,
              M[1]*v.x+M[4]*v.y+M[7]*v.z,
              M[2]*v.x+M[5]*v.y+M[8]*v.z);
}
static vec4 operator*(const mat4& M, const vec4& v){
  return vec4(M[0]*v.x+M[4]*v.y+M[8]*v.z+M[12]*v.w,
              M[1]*v.x+M[5]*v.y+M[9]*v.z+M[13]*v.w,
              M[2]*v.x+M[6]*v.y+M[10]*v.z+M[14]*v.w,
              M[3]*v.x+M[7]*v.y+M[11]*v.z+M[15]*v.w);
}

vec4 gl_FragColor;
`;

const TYPE_RE = '(?:int|float|vec2|vec3|vec4|mat2|mat3|mat4)';
// Qualified fixed-array parameters: out/inout become references to the
// length-carrying wrapper; in and omitted directions use it by value.
const QUAL_ARR_RE = new RegExp(
  `\\b(inout|out|in)\\s+(${TYPE_RE})\\s+([A-Za-z_]\\w*)\\s*\\[(\\d+)\\]`,
  'g'
);
// Qualified scalar/vector/matrix parameters (not arrays).
const QUAL_SCALAR_RE = new RegExp(
  `\\b(inout|out|in)\\s+(${TYPE_RE})\\s+([A-Za-z_]\\w*)(?!\\s*\\[)`,
  'g'
);
// Unqualified fixed-array declarations (parameters and locals).
const ARR_RE = new RegExp(
  `\\b(${TYPE_RE})\\s+([A-Za-z_]\\w*)\\s*\\[(\\d+)\\]`,
  'g'
);
const BARE_IN_RE = new RegExp(`\\bin\\s+(?=${TYPE_RE})`, 'g');

function toCpp(source) {
  return source
    .replace(/\bmain\s*\(/g, 'shader_main(')
    .replace(QUAL_ARR_RE, (m, dir, type, name, count) =>
      dir === 'in'
        ? `garr<${type},${count}> ${name}`
        : `garr<${type},${count}>& ${name}`
    )
    .replace(QUAL_SCALAR_RE, (m, dir, type, name) =>
      dir === 'in' ? `${type} ${name}` : `${type}& ${name}`
    )
    .replace(ARR_RE, (m, type, name, count) => `garr<${type},${count}> ${name}`)
    .replace(BARE_IN_RE, '');
}

export function execute(source,expected,label){
 if(expected.length!==4||!expected.every(Number.isFinite))throw Error('invalid expected values');
 if(!/^[A-Za-z0-9_-]+$/.test(label))throw Error('invalid bridge label');
 const dir=path.resolve('.task-build',label);fs.mkdirSync(dir,{recursive:true});
 // Rename main and translate GLSL parameter direction keywords to C++.
 const code=toCpp(source);
 const cpp=`${PREAMBLE}\n${code}\nint main(){shader_main();const float actual[]={gl_FragColor.x,gl_FragColor.y,gl_FragColor.z,gl_FragColor.w};const double expected[]={${expected.join(',')}};for(int i=0;i<4;++i){if(!std::isfinite(actual[i])){std::fprintf(stderr,"NONFINITE component=%d\\n",i);return 81;}if(std::fabs(double(actual[i])-expected[i])>1e-5){std::fprintf(stderr,"VALUE_MISMATCH component=%d actual=%g expected=%g\\n",i,actual[i],expected[i]);return 82;}}std::puts("SHADER_CPU_VALUES_OK ${label}");}\n`;
 const file=path.join(dir,'shader.cpp'),exe=path.join(dir,'shader');fs.rmSync(exe,{force:true});fs.rmSync(path.join(dir,'generated.frag'),{force:true});fs.writeFileSync(path.join(dir,'generated.frag'),source);fs.writeFileSync(file,cpp);
 const built=cp.spawnSync('c++',['-std=c++17',file,'-o',exe],{encoding:'utf8'});if(built.status!==0)throw Error('SHADER_CPU_COMPILE_FAILED\n'+built.stderr);
 const r=cp.spawnSync(exe,[],{encoding:'utf8'});process.stdout.write(r.stdout);if(r.status!==0)throw Error('SHADER_CPU_EXECUTE_FAILED exit='+r.status+'\n'+r.stderr);return true;
}
