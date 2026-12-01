#include <cassert>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include "largeheap.h"
extern "C" void *xxmalloc(size_t);
extern "C" void xxfree(void*);
extern "C" size_t xxmalloc_usable_size(void*);
int main(){
 const size_t page=(size_t)sysconf(_SC_PAGESIZE); assert(page>0);
 LargeHeap<HL::MmapWrapper> h; const size_t n=3*page;
 auto *p=(unsigned char*)h.malloc(n);assert(p);memset(p,0xa5,n);
 assert(h.getSize(p)==n);assert(p[0]==0xa5 && p[n-1]==0xa5);
 assert(h.free(p));assert(h.getSize(p)==0);assert(!h.free(p));
 printf("LARGE_HEAP pages=3 bytes=%zu data=165 released=1\n",n);
 const size_t big=2*1024*1024+16;auto*q=(unsigned char*)xxmalloc(big);assert(q);
 q[0]=17;q[big-1]=29;assert(q[0]+q[big-1]==46);assert(xxmalloc_usable_size(q)>=big);
 xxfree(q);puts("PRODUCTION xxmalloc bytes=2097168 checksum=46");puts("BASELINE_COMPLETE");
}
