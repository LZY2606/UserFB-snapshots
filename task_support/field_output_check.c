/* Output plumbing checks. This does not implement field encoding or motion parsing. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static int headers(const char *path) {
    FILE *f=fopen(path,"rb"); if(!f)return 2;
    if(fseek(f,0,SEEK_END)){fclose(f);return 2;} long n=ftell(f);rewind(f);
    if(n<16){fclose(f);return 2;}uint8_t *p=malloc((size_t)n);if(!p){fclose(f);return 2;}
    if(fread(p,1,(size_t)n,f)!=(size_t)n){free(p);fclose(f);return 2;}fclose(f);
    unsigned pics=0,fields=0,seq=0,prev=0;
    for(long i=0;i+8<n;i++)if(!p[i]&&!p[i+1]&&p[i+2]==1) {
        if(p[i+3]==0) pics++;
        if(p[i+3]==0xb3) {unsigned w=(p[i+4]<<4)|(p[i+5]>>4),h=((p[i+5]&15)<<8)|p[i+6];if(w!=64||h!=64){free(p);return 3;}seq++;}
        if(p[i+3]==0xb5&&(p[i+4]>>4)==8) {
            unsigned s=p[i+6]&3;
            if((s!=1&&s!=2)||(fields%2&&s==prev)){fprintf(stderr,"expected paired field structures, got %u at extension %u\n",s,fields);free(p);return 4;}
            prev=s;fields++;
        }
    }
    free(p);if(!seq||pics!=16||fields!=16){fprintf(stderr,"expected 16 field pictures, got pictures=%u fields=%u\n",pics,fields);return 5;}
    printf("FIELD_OUTPUT_HEADERS pictures=%u fields=%u size=64x64\n",pics,fields);return 0;
}
static int pixels(const char *ap,const char *bp) {
    FILE *a=fopen(ap,"rb"),*b=fopen(bp,"rb");if(!a||!b)return 2;
    size_t n=0;unsigned max=0;uint64_t energy=0,sum=0;int x,y;
    while((x=fgetc(a))!=EOF) {
        y=fgetc(b);if(y==EOF)return 3;unsigned e=(unsigned)abs(x-y);if(e>max)max=e;sum+=e;energy+=(unsigned)x*x;n++;
        if(e>3){fprintf(stderr,"pixel mismatch byte=%zu recon=%d decoded=%d\n",n-1,x,y);return 4;}
    }
    if(fgetc(b)!=EOF||n!=8*64*64*3/2||!energy)return 5;
    fclose(a);fclose(b);printf("FIELD_OUTPUT_PIXELS pairs=8 bytes=%zu max_error=%u abs_sum=%llu\n",n,max,(unsigned long long)sum);return 0;
}
int main(int argc,char **argv){if(argc==3&&argv[1][0]=='h')return headers(argv[2]);if(argc==4&&argv[1][0]=='p')return pixels(argv[2],argv[3]);return 2;}
