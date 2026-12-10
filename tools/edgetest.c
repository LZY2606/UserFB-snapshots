#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../src/fluxsort.h"

typedef struct { uint32_t key; uint32_t seq; uint64_t pad[3]; } rec;
static uint64_t st;
static uint64_t rng(void){uint64_t z=(st+=0x9E3779B97F4A7C15ULL);z=(z^(z>>30))*0xBF58476D1CE4E5B9ULL;z=(z^(z>>27))*0x94D049BB133111EBULL;return z^(z>>31);}
static int cmp(const void*a,const void*b){const rec*x=*(rec*const*)a,*y=*(rec*const*)b;return(x->key>y->key)-(x->key<y->key);}

static int trial(size_t n, unsigned dom, int ordered){
	rec *a=malloc((n?n:1)*sizeof(rec)), *orig=malloc((n?n:1)*sizeof(rec));
	st=n*7+dom*13+(ordered?1:99);
	for(size_t i=0;i<n;i++){
		uint32_t k = ordered ? (uint32_t)((unsigned long long)i*dom/(n?n:1)) : (uint32_t)(rng()%dom);
		a[i].key=k; a[i].seq=(uint32_t)i; a[i].pad[0]=rng();a[i].pad[1]=rng();a[i].pad[2]=rng();
	}
	memcpy(orig,a,n*sizeof(rec));
	fluxsort_size(a,n,sizeof(rec),cmp);
	int bad=0;
	for(size_t i=1;i<n;i++)
		if(a[i-1].key>a[i].key || (a[i-1].key==a[i].key && a[i-1].seq>a[i].seq)){bad=1;break;}
	if(!bad){ // every record's payload matches its original identity
		for(size_t i=0;i<n;i++){
			uint32_t s=a[i].seq;
			if(s>=n || memcmp(a[i].pad,orig[s].pad,sizeof(a[i].pad))){bad=2;break;}
		}
	}
	if(bad)printf("FAIL n=%zu dom=%u ordered=%d bad=%d\n",n,dom,ordered,bad);
	free(a);free(orig);
	return bad;
}
int main(void){
	int f=0;
	unsigned doms[]={1,2,8,9,15,16,17,37,95,96,97,127,128,129,200,500};
	size_t ns[]={0,1,2,5,100,4096,4097,50000,400000};
	for(unsigned k=0;k<sizeof(doms)/sizeof(doms[0]);k++)
		for(unsigned s=0;s<sizeof(ns)/sizeof(ns[0]);s++)
			for(int o=0;o<2;o++)
				f+=trial(ns[s],doms[k],o);
	if(!f)printf("ALL EDGE TESTS PASSED\n");else printf("%d FAILURES\n",f);
	return f?1:0;
}
