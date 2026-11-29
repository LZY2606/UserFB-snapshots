import fs from 'node:fs';import path from 'node:path';import cp from 'node:child_process';
export function execute(source,expected,label){
 if(expected.length!==4||!expected.every(Number.isFinite))throw Error('invalid expected values');
 if(!/^[A-Za-z0-9_-]+$/.test(label))throw Error('invalid bridge label');
 const dir=path.resolve('.task-build',label);fs.mkdirSync(dir,{recursive:true});
 // Deliberately bounded bridge for fixed scalar/vec3 callback fixtures, not a GLSL compiler.
 const code=source.replace(/\bvoid\s+main\s*\(\s*\)/,'void shader_main()').replace(/\bin\s+(?=float|vec3|vec4)/g,'');
 const cpp=`#include <cmath>\n#include <cstdio>\nstruct vec3{float x,y,z;vec3(float a):x(a),y(a),z(a){}vec3(float a,float b,float c):x(a),y(b),z(c){}};\nvec3 operator+(vec3 a,vec3 b){return vec3(a.x+b.x,a.y+b.y,a.z+b.z);}\nvec3 operator*(vec3 a,float b){return vec3(a.x*b,a.y*b,a.z*b);}\nstruct vec4{float x,y,z,w;vec4():x(0),y(0),z(0),w(0){}vec4(float a):x(a),y(a),z(a),w(a){}vec4(float a,vec3 b):x(a),y(b.x),z(b.y),w(b.z){}vec4(float a,float b,float c,float d):x(a),y(b),z(c),w(d){}};\nvec4 gl_FragColor;\n${code}\nint main(){shader_main();const float actual[]={gl_FragColor.x,gl_FragColor.y,gl_FragColor.z,gl_FragColor.w};const double expected[]={${expected.join(',')}};for(int i=0;i<4;++i){if(!std::isfinite(actual[i])){std::fprintf(stderr,"NONFINITE component=%d\\n",i);return 81;}if(std::fabs(double(actual[i])-expected[i])>1e-5){std::fprintf(stderr,"VALUE_MISMATCH component=%d actual=%g expected=%g\\n",i,actual[i],expected[i]);return 82;}}std::puts("SHADER_CPU_VALUES_OK ${label}");}\n`;
 const file=path.join(dir,'shader.cpp'),exe=path.join(dir,'shader');fs.rmSync(exe,{force:true});fs.rmSync(path.join(dir,'generated.frag'),{force:true});fs.writeFileSync(path.join(dir,'generated.frag'),source);fs.writeFileSync(file,cpp);
 const built=cp.spawnSync('c++',['-std=c++17',file,'-o',exe],{encoding:'utf8'});if(built.status!==0)throw Error('SHADER_CPU_COMPILE_FAILED\n'+built.stderr);
 const r=cp.spawnSync(exe,[],{encoding:'utf8'});process.stdout.write(r.stdout);if(r.status!==0)throw Error('SHADER_CPU_EXECUTE_FAILED exit='+r.status+'\n'+r.stderr);return true;
}
