#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../src/fluxsort.h"

static unsigned long long cmp_calls;

typedef struct { uint32_t key; uint32_t tag; uint64_t seq; uint8_t payload[8]; } rec24;
typedef struct { uint32_t key; uint32_t tag; uint64_t seq; uint64_t a; uint64_t b; uint64_t c; } rec40;

static uint64_t rng_state;
static uint64_t rng(void){uint64_t z=(rng_state+=0x9E3779B97F4A7C15ULL);z=(z^(z>>30))*0xBF58476D1CE4E5B9ULL;z=(z^(z>>27))*0x94D049BB133111EBULL;return z^(z>>31);}

static int cmp24(const void*a,const void*b){const rec24*x=*(rec24*const*)a,*y=*(rec24*const*)b;cmp_calls++;return(x->key>y->key)-(x->key<y->key);}
static int cmp40(const void*a,const void*b){const rec40*x=*(rec40*const*)a,*y=*(rec40*const*)b;cmp_calls++;return(x->key>y->key)-(x->key<y->key);}

// distributions: 0 random few(9)  1 all equal  2 ordered  3 reverse  4 two-value
//               5 moderate(37)  6 unique  7 mostly-equal  8 domain > sample
static uint32_t genkey(int dist, size_t i, size_t n)
{
	switch(dist){
		case 0: return 100+(uint32_t)(rng()%9);
		case 1: return 7;
		case 2: return (uint32_t)(i*9/(n?n:1));
		case 3: return (uint32_t)(9-(i*9/(n?n:1)));
		case 4: return (rng()&1)?1:2;
		case 5: return 1000+(uint32_t)(rng()%37);
		case 6: return (uint32_t)rng();
		case 7: return (rng()%20==0)?(uint32_t)rng():5;
		case 8: return 100+(uint32_t)(rng()%200); // 200 values > accept(96), exercises fallback
	}
	return 0;
}

// stable bottom-up merge sort over indices, keyed on keys[]
static void stable_idx_sort(const uint32_t *keys, size_t *idx, size_t n)
{
	size_t *tmp=malloc((n?n:1)*sizeof(size_t));
	for(size_t i=0;i<n;i++)idx[i]=i;
	for(size_t w=1;w<n;w*=2){
		for(size_t lo=0;lo<n;lo+=2*w){
			size_t mid=lo+w; if(mid>n)mid=n;
			size_t hi=lo+2*w; if(hi>n)hi=n;
			size_t i=lo,j=mid,k=lo;
			while(i<mid&&j<hi){
				if(keys[idx[i]]<=keys[idx[j]])tmp[k++]=idx[i++];
				else tmp[k++]=idx[j++];
			}
			while(i<mid)tmp[k++]=idx[i++];
			while(j<hi)tmp[k++]=idx[j++];
		}
		memcpy(idx,tmp,n*sizeof(size_t));
	}
	free(tmp);
}

static int test_width24(size_t n, int dist)
{
	rec24 *a=malloc((n?n:1)*sizeof(rec24));
	size_t *idx=malloc((n?n:1)*sizeof(size_t));
	uint32_t *keys=malloc((n?n:1)*sizeof(uint32_t));
	rng_state = n*1315423911u + dist*2654435761u + 1;
	for(size_t i=0;i<n;i++){
		a[i].key=genkey(dist,i,n); a[i].tag=(uint32_t)rng(); a[i].seq=i;
		for(int k=0;k<8;k++)a[i].payload[k]=(uint8_t)rng();
		keys[i]=a[i].key;
	}
	rec24 *orig=malloc((n?n:1)*sizeof(rec24));
	memcpy(orig,a,n*sizeof(rec24));
	stable_idx_sort(keys, idx, n);
	rec24 *want=malloc((n?n:1)*sizeof(rec24));
	for(size_t i=0;i<n;i++)want[i]=orig[idx[i]];

	cmp_calls=0;
	fluxsort_size(a,n,sizeof(rec24),cmp24);

	int bad=0;
	for(size_t i=0;i<n;i++){
		if(memcmp(&a[i],&want[i],sizeof(rec24))!=0){bad=1;break;}
	}
	// stability: equal keys keep seq order
	for(size_t i=1;i<n;i++){
		if(a[i-1].key==a[i].key && a[i-1].seq>a[i].seq){bad=2;break;}
	}
	// all original records still present (multiset of seq)
	if(bad==0){
		unsigned char *seen=calloc(n?n:1,1);
		for(size_t i=0;i<n;i++){if(a[i].seq>=n||seen[a[i].seq]){bad=3;break;}seen[a[i].seq]=1;}
		free(seen);
	}
	if(bad)printf("FAIL width24 n=%zu dist=%d bad=%d\n",n,dist,bad);
	free(a);free(orig);free(keys);free(idx);free(want);
	return bad;
}

static int test_width40(size_t n, int dist)
{
	rec40 *a=malloc((n?n:1)*sizeof(rec40));
	rec40 *want=malloc((n?n:1)*sizeof(rec40));
	rng_state = n*40503u + dist*97u + 7;
	for(size_t i=0;i<n;i++){a[i].key=genkey(dist,i,n);a[i].tag=(uint32_t)rng();a[i].seq=i;a[i].a=rng();a[i].b=rng();a[i].c=rng();}
	rec40 *orig=malloc((n?n:1)*sizeof(rec40));
	memcpy(orig,a,n*sizeof(rec40));
	size_t *idx=malloc((n?n:1)*sizeof(size_t));
	uint32_t *keys=malloc((n?n:1)*sizeof(uint32_t));
	for(size_t i=0;i<n;i++)keys[i]=a[i].key;
	stable_idx_sort(keys,idx,n);
	for(size_t i=0;i<n;i++)want[i]=orig[idx[i]];
	fluxsort_size(a,n,sizeof(rec40),cmp40);
	int bad=0;
	for(size_t i=0;i<n;i++)if(memcmp(&a[i],&want[i],sizeof(rec40))){bad=1;break;}
	if(bad)printf("FAIL width40 n=%zu dist=%d\n",n,dist);
	free(a);free(want);free(orig);free(idx);free(keys);
	return bad;
}

int main(void)
{
	int fails=0;
	size_t sizes[]={0,1,2,3,4,5,7,8,15,16,17,31,32,33,63,64,100,127,128,129,255,256,257,
	                1000,4095,4096,4097,10000,65535,65536,100000,300000};
	for(unsigned s=0;s<sizeof(sizes)/sizeof(sizes[0]);s++)
		for(int d=0;d<9;d++){
			fails+=test_width24(sizes[s],d);
			if(sizes[s]<=100000) fails+=test_width40(sizes[s],d);
		}
	// large runs covering all paths end to end
	fails+=test_width24(1500000,0);
	fails+=test_width24(3000000,5);
	fails+=test_width24(1500000,6);
	fails+=test_width40(1500000,0);
	fails+=test_width40(1500000,6);
	if(!fails)printf("ALL PROPERTY TESTS PASSED\n");
	else printf("%d FAILURES\n",fails);
	return fails?1:0;
}
