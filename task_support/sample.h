#pragma once
// A small normal compute Shader used by the baseline, ABI consumer and future example.
static const char* task_shared_shader = R"GLSL(#version 430
layout(local_size_x=2,local_size_y=1,local_size_z=1) in;
layout(rgba32f,binding=0) writeonly uniform image2D dst;
shared uint a[2];
shared uint b[2];
void main() {
 uint i=gl_LocalInvocationIndex;
 a[i]=i+10u;
 barrier();
 uint saved=a[1u-i];
 barrier();
 b[i]=saved+3u;
 barrier();
 imageStore(dst,ivec2(int(i),0),vec4(float(b[1u-i])/255.0,float(i+2u)/255.0,4.0/255.0,1.0));
}
)GLSL";
