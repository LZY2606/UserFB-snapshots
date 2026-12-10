#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../src/fluxsort.h"

static unsigned long long cc;
static int cmp_generic(const void*a,const void*b){
	const unsigned char *x=*(unsigned char*const*)a,*y=*(unsigned char*const*)b;
	cc++;
	uint32_t kx,ky; memcpy(&kx,x,4); memcpy(&ky,y,4);
	return(kx>ky)-(kx<ky);
}
static uint64_t st;
static uint64_t rng(void){uint64_t z=(st+=0x9E3779B97F4A7C15ULL);z=(z^(z>>30))*0xBF58476D1CE4E5B9ULL;z=(z^(z>>27))*0x94D049BB133111EBULL;return z^(z>>31);}

static int run_width(size_t size, size_t n, int lc)
{
	unsigned char *a=malloc(n*size);
	unsigned char *orig=malloc(n*size);
	st=size*131+n+(lc?1:999);
	for(size_t i=0;i<n;i++){
		uint32_t k = lc ? (100+(uint32_t)(rng()%7)) : (uint32_t)rng();
		memcpy(a+i*size,&k,4);
		// sequence number at offset 4..7 for stability check
		uint32_t seq=(uint32_t)i; memcpy(a+i*size+4,&seq,4);
		for(size_t b=8;b<size;b++)a[i*size+b]=(unsigned char)rng();
	}
	memcpy(orig,a,n*size);
	cc=0;
	fluxsort_size(a,n,size,cmp_generic);
	int bad=0;
	for(size_t i=1;i<n;i++){
		uint32_t k0,k1,s0,s1;
		memcpy(&k0,a+(i-1)*size,4);memcpy(&k1,a+i*size,4);
		memcpy(&s0,a+(i-1)*size+4,4);memcpy(&s1,a+i*size+4,4);
		if(k0>k1 || (k0==k1 && s0>s1)){bad=1;break;}
	}
	// content: multiset of seq present, each record's bytes match its origin
	if(!bad){
		unsigned char *seen=calloc(n,1);
		for(size_t i=0;i<n;i++){
			uint32_t s; memcpy(&s,a+i*size+4,4);
			if(s>=n||seen[s]){bad=2;break;}
			seen[s]=1;
			if(memcmp(a+i*size+8,orig+(size_t)s*size+8,size-8)!=0){bad=3;break;}
		}
		free(seen);
	}
	if(bad)printf("FAIL size=%zu n=%zu lc=%d bad=%d\n",size,n,lc,bad);
	free(a);free(orig);
	return bad;
}

int main(void)
{
	int fails=0;
	size_t widths[]={1,3,4,7,8,12,16,24,25,32,33,40,48,64,100,128};
	size_t ns[]={0,1,2,3,17,1000,5000,300000};
	for(unsigned w=0;w<sizeof(widths)/sizeof(widths[0]);w++)
	{
		if(widths[w]<8) continue; // key+seq need 8 bytes
		for(unsigned k=0;k<sizeof(ns)/sizeof(ns[0]);k++)
			for(int lc=0;lc<2;lc++)
				fails+=run_width(widths[w],ns[k],lc);
	}
	if(!fails)printf("ALL WIDTH TESTS PASSED\n");else printf("%d FAILURES\n",fails);
	return fails?1:0;
}
