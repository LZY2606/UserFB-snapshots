#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../src/fluxsort.h"

static int cmp_int(const void*a,const void*b){int x=*(const int*)a,y=*(const int*)b;return(x>y)-(x<y);}
static int cmp_intp(const void*a,const void*b){const int*x=*(int*const*)a,*y=*(int*const*)b;return(*x>*y)-(*x<*y);}
static int cmp_ll(const void*a,const void*b){long long x=*(const long long*)a,y=*(const long long*)b;return(x>y)-(x<y);}

static uint64_t st;
static uint64_t rng(void){uint64_t z=(st+=0x9E3779B97F4A7C15ULL);z=(z^(z>>30))*0xBF58476D1CE4E5B9ULL;z=(z^(z>>27))*0x94D049BB133111EBULL;return z^(z>>31);}

int main(void)
{
	int fails=0;
	size_t sizes[]={0,1,2,3,16,33,127,1000,4097,50000};
	for(unsigned s=0;s<sizeof(sizes)/sizeof(sizes[0]);s++)
	{
		size_t n=sizes[s];
		// fluxsort on ints and long longs
		int *ai=malloc((n?n:1)*sizeof(int));
		long long *al=malloc((n?n:1)*sizeof(long long));
		st=n+1;
		for(size_t i=0;i<n;i++){ai[i]=(int)(rng()%97)-(int)(rng()%97);al[i]=(long long)rng();}
		fluxsort(ai,n,sizeof(int),cmp_int);
		fluxsort(al,n,sizeof(long long),cmp_ll);
		for(size_t i=1;i<n;i++){if(ai[i-1]>ai[i]){fails++;printf("fluxsort int fail n=%zu\n",n);break;}}
		for(size_t i=1;i<n;i++){if(al[i-1]>al[i]){fails++;printf("fluxsort ll fail n=%zu\n",n);break;}}
		free(ai);free(al);

		// fluxsort_prim on signed/unsigned 32 and 64
		int *p32=malloc((n?n:1)*4);
		long long *p64=malloc((n?n:1)*8);
		st=n+77;
		for(size_t i=0;i<n;i++){p32[i]=(int)rng();p64[i]=(long long)rng();}
		fluxsort_prim(p32,n,4);
		fluxsort_prim(p64,n,8);
		for(size_t i=1;i<n;i++){if(p32[i-1]>p32[i]){fails++;printf("prim32 fail n=%zu\n",n);break;}}
		for(size_t i=1;i<n;i++){if(p64[i-1]>p64[i]){fails++;printf("prim64 fail n=%zu\n",n);break;}}
		free(p32);free(p64);

		// fluxsort_size on pointer-array records via by-reference cmp
		typedef struct { int k; int seq; } pair;
		pair *pr=malloc((n?n:1)*sizeof(pair));
		st=n*3+5;
		for(size_t i=0;i<n;i++){pr[i].k=(int)(rng()%8);pr[i].seq=(int)i;}
		pair *orig=malloc((n?n:1)*sizeof(pair));
		memcpy(orig,pr,n*sizeof(pair));
		fluxsort_size(pr,n,sizeof(pair),cmp_intp);
		// stable: sorted by k, ties keep seq order
		for(size_t i=1;i<n;i++){
			if(pr[i-1].k>pr[i].k || (pr[i-1].k==pr[i].k && pr[i-1].seq>pr[i].seq)){fails++;printf("size fail n=%zu at %zu\n",n,i);break;}
		}
		// content preservation
		unsigned char *seen=calloc(n?n:1,1);
		for(size_t i=0;i<n;i++){if(pr[i].seq<0||(size_t)pr[i].seq>=n||seen[pr[i].seq]){fails++;printf("size content fail n=%zu\n",n);break;}seen[pr[i].seq]=1;}
		free(seen);free(pr);free(orig);
	}
	if(!fails)printf("ALL PUBLIC API TESTS PASSED\n");
	else printf("%d FAILURES\n",fails);
	return fails?1:0;
}
