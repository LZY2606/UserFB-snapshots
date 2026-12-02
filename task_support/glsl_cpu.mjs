import fs from 'node:fs';import path from 'node:path';import cp from 'node:child_process';

// Bounded GLSL-to-C++ execution bridge for the generated test shaders.
// It is deliberately not a GLSL compiler: it supplies small value types for
// the scalar/vector (and simple array) fixtures used by the tests, strips
// GLSL-only parameter direction keywords and renames main(), then compiles
// the generated function bodies verbatim with a C++17 compiler.
const PRELUDE = `#include <cmath>
#include <cstdio>
struct vec2{float x,y;vec2():x(0),y(0){}vec2(float a):x(a),y(a){}vec2(float a,float b):x(a),y(b){}float& operator[](int i){return (&x)[i];}float operator[](int i)const{return (&x)[i];}};
struct vec3{float x,y,z;vec3():x(0),y(0),z(0){}vec3(float a):x(a),y(a),z(a){}vec3(float a,float b,float c):x(a),y(b),z(c){}float& operator[](int i){return (&x)[i];}float operator[](int i)const{return (&x)[i];}};
struct vec4{float x,y,z,w;vec4():x(0),y(0),z(0),w(0){}vec4(float a):x(a),y(a),z(a),w(a){}vec4(vec3 b):x(b.x),y(b.y),z(b.z),w(1.0f){}vec4(float a,vec3 b):x(a),y(b.x),z(b.y),w(b.z){}vec4(vec3 b,float a):x(b.x),y(b.y),z(b.z),w(a){}vec4(float a,vec2 b,float c):x(a),y(b.x),z(b.y),w(c){}vec4(vec2 b,vec2 c):x(b.x),y(b.y),z(c.x),w(c.y){}vec4(float a,float b,float c,float d):x(a),y(b),z(c),w(d){}float& operator[](int i){return (&x)[i];}float operator[](int i)const{return (&x)[i];}};
vec2 operator+(vec2 a,vec2 b){return vec2(a.x+b.x,a.y+b.y);}
vec2 operator-(vec2 a,vec2 b){return vec2(a.x-b.x,a.y-b.y);}
vec2 operator*(vec2 a,float b){return vec2(a.x*b,a.y*b);}
vec2 operator*(float b,vec2 a){return a*b;}
vec3 operator+(vec3 a,vec3 b){return vec3(a.x+b.x,a.y+b.y,a.z+b.z);}
vec3 operator-(vec3 a,vec3 b){return vec3(a.x-b.x,a.y-b.y,a.z-b.z);}
vec3 operator*(vec3 a,float b){return vec3(a.x*b,a.y*b,a.z*b);}
vec3 operator*(float b,vec3 a){return a*b;}
vec4 operator+(vec4 a,vec4 b){return vec4(a.x+b.x,a.y+b.y,a.z+b.z,a.w+b.w);}
vec4 operator-(vec4 a,vec4 b){return vec4(a.x-b.x,a.y-b.y,a.z-b.z,a.w-b.w);}
vec4 operator*(vec4 a,float b){return vec4(a.x*b,a.y*b,a.z*b,a.w*b);}
vec4 operator*(float b,vec4 a){return a*b;}
vec4 gl_FragColor;
`;

export function execute(source,expected,label){
 if(expected.length!==4||!expected.every(Number.isFinite))throw Error('invalid expected values');
 if(!/^[A-Za-z0-9_-]+$/.test(label))throw Error('invalid bridge label');
 const dir=path.resolve('.task-build',label);fs.mkdirSync(dir,{recursive:true});
 // Rename main() and translate GLSL-only parameter directions to C++:
 // `in` is dropped, `out`/`inout` become references so writes propagate.
 // The generated function bodies are otherwise valid C++ for the fixture subset.
 const TYPE='(?:int|float|vec[234]|mat[234])';
 const ref=(m,type,name)=>`${type}& ${name}`;
 const code=source.replace(/\bvoid\s+main\s*\(\s*\)/,'void shader_main()')
   .replace(new RegExp('\\b(?:out|inout)\\s+('+TYPE+')(\\s*[A-Za-z_])','g'),ref)
   .replace(new RegExp('\\bin\\s+('+TYPE+')\\b','g'),'$1');
 const cpp=`${PRELUDE}${code}
int main(){shader_main();const float actual[]={gl_FragColor.x,gl_FragColor.y,gl_FragColor.z,gl_FragColor.w};const double expected[]={${expected.join(',')}};for(int i=0;i<4;++i){if(!std::isfinite(actual[i])){std::fprintf(stderr,"NONFINITE component=%d\\n",i);return 81;}if(std::fabs(double(actual[i])-expected[i])>1e-5){std::fprintf(stderr,"VALUE_MISMATCH component=%d actual=%g expected=%g\\n",i,actual[i],expected[i]);return 82;}}std::puts("SHADER_CPU_VALUES_OK ${label}");}
`;
 const file=path.join(dir,'shader.cpp'),exe=path.join(dir,'shader');fs.rmSync(exe,{force:true});fs.rmSync(path.join(dir,'generated.frag'),{force:true});fs.writeFileSync(path.join(dir,'generated.frag'),source);fs.writeFileSync(file,cpp);
 const built=cp.spawnSync('c++',['-std=c++17',file,'-o',exe],{encoding:'utf8'});if(built.status!==0)throw Error('SHADER_CPU_COMPILE_FAILED\n'+built.stderr);
 const r=cp.spawnSync(exe,[],{encoding:'utf8'});process.stdout.write(r.stdout);if(r.status!==0)throw Error('SHADER_CPU_EXECUTE_FAILED exit='+r.status+'\n'+r.stderr);return true;
}
