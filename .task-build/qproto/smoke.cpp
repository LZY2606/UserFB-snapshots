#include "portablegl.h"
#include <cstdio>
#include <cstring>
#include <vector>
#include <cmath>

struct Rec { float x,y,z,w,t; };
static std::vector<Rec> recs;
static int vs_calls = 0;

static void smoke_vs(float* out, vec4* a, Shader_Builtins* b, void*) {
    ++vs_calls;
    b->gl_Position = a[0];
    out[0] = a[1].x;
}
static void smoke_fs(float* in, Shader_Builtins* b, void*) {
    recs.push_back({b->gl_FragCoord.x,b->gl_FragCoord.y,b->gl_FragCoord.z,b->gl_FragCoord.w,in[0]});
    b->gl_FragColor = make_v4(1,0,0,1);
}

int main() {
    const int W=64,H=64;
    std::vector<pix_t> pix(W*H, 0);
    pix_t* pp = pix.data();
    glContext ctx;
    if (!init_glContext(&ctx, &pp, W, H)) { printf("init fail\n"); return 1; }
    set_glContext(&ctx);
    glClearColor(0,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
    GLenum interp[1] = { PGL_SMOOTH };
    GLuint prog = pglCreateProgram(smoke_vs, smoke_fs, 1, interp, GL_FALSE);
    glUseProgram(prog);
    glLineWidth(2.0f);

    // One arc in clip space (w=1): endpoints low, control high.
    float v[3][5] = {
        {-0.75f,-0.20f,0.0f,1.0f, 0.0f},
        { 0.00f, 0.70f,0.0f,1.0f, 0.5f},
        { 0.75f,-0.20f,0.0f,1.0f, 1.0f},
    };
    GLuint buf; glGenBuffers(1,&buf); glBindBuffer(GL_ARRAY_BUFFER,buf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    glVertexAttribPointer(0,4,GL_FLOAT,GL_FALSE,5*sizeof(float),(void*)0);
    glVertexAttribPointer(1,1,GL_FLOAT,GL_FALSE,5*sizeof(float),(void*)(4*sizeof(float)));
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);

    glDrawArrays(GL_QUADRATIC_CURVES_PGL, 0, 3);
    printf("err=%d vs_calls=%d fs_calls=%zu\n", glGetError(), vs_calls, recs.size());
    // ASCII map using PGL buffer convention: index (H-1-iy)*W+ix
    for (int iy=H-1; iy>=0; iy-=2) {
        for (int ix=0; ix<W; ix+=2) {
            pix_t p = pix[(H-1-iy)*W+ix];
            int r = p & 0xFF;
            putchar(r>100 ? '#' : '.');
        }
        putchar('\n');
    }
    // print a few records sorted by y,x
    for (size_t i=0;i<recs.size() && i<8;++i)
        printf("rec frag=(%.2f,%.2f) z=%.4f w=%.5f tcode=%.5f\n", recs[i].x,recs[i].y,recs[i].z,recs[i].w,recs[i].t);
    // sanity: tcode should be in [0,1] and fragcoord centers half-integer
    int bad=0;
    for (auto& r: recs) {
        if (r.t < -1e-4f || r.t > 1+1e-4f) bad++;
        if (fabsf(r.x - floorf(r.x)-0.5f) > 1e-3f) bad++;
    }
    printf("bad=%d\n", bad);
    free_glContext(&ctx);
    return bad ? 2 : 0;
}
