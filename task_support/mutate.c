/* Fixed regression faults, not a reference implementation. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct fault{const char *name,*from,*to;};
static const struct fault faults[]={
 {"dup_income","buf_delta=_enc->rc.bits_per_frame*(1+_enc->dup_count);","buf_delta=_enc->rc.bits_per_frame;"},
 {"trial_commit","if(!_trial){\n    _enc->rc.fullness+=buf_delta-_bits;","if(1){\n    _enc->rc.fullness+=buf_delta-_bits;"},
 {"window_sum","_enc->rc.scale_sum[qti]-=oc_bexp_q24(_enc->rc.prev_metrics.log_scale);","_enc->rc.scale_sum[qti]-=0;"}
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
