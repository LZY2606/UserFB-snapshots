#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#define FONS_VERTEX_COUNT 18
#define FONTSTASH_IMPLEMENTATION
#include "fontstash.h"
typedef struct {int accept,updates,draws;float positions[512];int floats;} Trace;
static int update(void*p,int*r,const unsigned char*d){Trace*t=p;assert(r&&d);t->updates++;return t->accept;}
static void draw(void*p,const float*v,const float*uv,const unsigned int*c,int n){Trace*t=p;assert(v&&uv&&c&&n>0);assert(t->accept);for(int i=0;i<n*2;i++){assert(t->floats<512);t->positions[t->floats++]=v[i];}t->draws++;}
int main(void){
 Trace t={0};FONSparams p={0};p.width=p.height=128;p.flags=FONS_ZERO_TOPLEFT;p.userPtr=&t;p.renderDraw=draw;
 FONScontext*s=fonsCreateInternal(&p);assert(s);int id=fonsAddFont(s,"local","example/DroidSerif-Regular.ttf");assert(id!=FONS_INVALID);fonsSetFont(s,id);fonsSetSize(s,20);fonsSetUploadCallback(s,update);
 const char*text="AB";FONSdrawProgress r=fonsDrawTextAsync(s,0,20,text,NULL);assert(r.next==text+2&&r.blocked);assert(t.draws==0&&t.updates>0);
 assert(!fonsExpandAtlas(s,256,256));int w,h;fonsGetAtlasSize(s,&w,&h);assert(w==128&&h==128);
 int previousUpdates=t.updates;int dirty[4];(void)fonsValidateTexture(s,dirty);
 t.accept=1;assert(fonsRetryUpload(s));assert(t.updates==previousUpdates+1);assert(t.draws==1);assert(fonsRetryUpload(s));assert(t.draws==1);fonsDeleteInternal(s);

 Trace ref={0};ref.accept=1;p.userPtr=&ref;FONScontext*rs=fonsCreateInternal(&p);assert(rs);id=fonsAddFont(rs,"local","example/DroidSerif-Regular.ttf");fonsSetFont(rs,id);fonsSetSize(rs,20);fonsSetAlign(rs,FONS_ALIGN_CENTER|FONS_ALIGN_BASELINE);
 const char*longText="AVAVAVAV";fonsDrawText(rs,50,20,longText,NULL);fonsDeleteInternal(rs);
 Trace actual={0};p.userPtr=&actual;s=fonsCreateInternal(&p);assert(s);id=fonsAddFont(s,"local","example/DroidSerif-Regular.ttf");fonsSetFont(s,id);fonsSetSize(s,20);fonsSetAlign(s,FONS_ALIGN_CENTER|FONS_ALIGN_BASELINE);fonsSetUploadCallback(s,update);
 r=fonsDrawTextAsync(s,50,20,longText,NULL);assert(r.blocked&&r.next<longText+8);actual.accept=1;assert(fonsRetryUpload(s));
 for(int i=0;r.next<longText+8&&i<10;i++)r=fonsContinueTextAsync(s);
 assert(r.next==longText+8&&!r.blocked);assert(actual.floats==ref.floats);for(int i=0;i<actual.floats;i++)assert(fabsf(actual.positions[i]-ref.positions[i])<0.0001f);fonsDeleteInternal(s);
}
