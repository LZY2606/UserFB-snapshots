/* Fixed regression faults, not a reference implementation. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct fault{const char *name,*from,*to;};
static const struct fault faults[]={
 {"boundary_late","if (pEncCtx->iCheckWindowInterval >= TIME_CHECK_WINDOW || pEncCtx->iCheckWindowInterval == 0)","if (pEncCtx->iCheckWindowInterval > TIME_CHECK_WINDOW || pEncCtx->iCheckWindowInterval == 0)"},
 {"skip_odd_income","pWelsSvcRc->iBufferFullnessSkip = pWelsSvcRc->iBufferFullnessSkip - kiOutputBits;\n  pWelsSvcRc->iBufferMaxBRFullness[EVEN_TIME_WINDOW] -= kiOutputMaxBits;\n  pWelsSvcRc->iBufferMaxBRFullness[ODD_TIME_WINDOW] -= kiOutputMaxBits;","pWelsSvcRc->iBufferFullnessSkip = pWelsSvcRc->iBufferFullnessSkip - kiOutputBits;\n  pWelsSvcRc->iBufferMaxBRFullness[EVEN_TIME_WINDOW] -= kiOutputMaxBits;\n  pWelsSvcRc->iBufferMaxBRFullness[ODD_TIME_WINDOW] -= 0;"}
};
int main(int argc,char **argv){FILE *f;long n;char *b,*p;size_t j;const struct fault *v=NULL;
 if(argc!=4)return 2;for(j=0;j<sizeof(faults)/sizeof(*faults);j++)if(!strcmp(argv[1],faults[j].name))v=faults+j;if(!v)return 2;
 f=fopen(argv[2],"rb");if(!f)return 3;if(fseek(f,0,SEEK_END)||((n=ftell(f))<0)||fseek(f,0,SEEK_SET))return 3;
 b=malloc((size_t)n+1);if(!b)return 3;if(fread(b,1,(size_t)n,f)!=(size_t)n)return 3;fclose(f);b[n]=0;
 p=strstr(b,v->from);if(!p||strstr(p+strlen(v->from),v->from)){fprintf(stderr,"fault anchor not unique\n");free(b);return 4;}
 f=fopen(argv[3],"wb");if(!f){free(b);return 3;}
 if(fwrite(b,1,(size_t)(p-b),f)!=(size_t)(p-b)||fputs(v->to,f)==EOF||fputs(p+strlen(v->from),f)==EOF||fclose(f)){free(b);return 3;}
 free(b);printf("FAULT_SOURCE %s\n",argv[1]);return 0;
}
