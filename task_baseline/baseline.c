#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define FONTSTASH_IMPLEMENTATION
#include "fontstash.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
 FONSparams params={0}; params.width=128;params.height=128;params.flags=FONS_ZERO_TOPLEFT;
 FONScontext *stash=fonsCreateInternal(&params);assert(stash);
 int id=fonsAddFont(stash,"droid","example/DroidSerif-Regular.ttf");assert(id>=0);
 fonsSetFont(stash,id);fonsSetSize(stash,20);
 FONStextIter it;FONSquad quad;
 assert(fonsTextIterInit(stash,&it,10,28,"AV",NULL));
 assert(fonsTextIterNext(stash,&it,&quad) && quad.x1>quad.x0 && quad.s1>quad.s0);
 float a=it.nextx; assert(fonsTextIterNext(stash,&it,&quad) && it.nextx>a && quad.x1>quad.x0);
 assert(!fonsTextIterNext(stash,&it,&quad));fonsDeleteInternal(stash);
 puts("BASELINE_OK glyph_quads=2 positive_advances=2");
}
