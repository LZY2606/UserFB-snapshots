#include "mdct.h"
#include "ltpf.h"
#include "task_support/counters.h"
unsigned task_mdct_calls,task_ltpf_calls;
void task_reset_counts(void){task_mdct_calls=task_ltpf_calls=0;}
void task_real_mdct_forward(enum lc3_dt,enum lc3_srate,enum lc3_srate,const float*,float*,float*);
bool task_real_ltpf_analyse(enum lc3_dt,enum lc3_srate,lc3_ltpf_analysis_t*,const int16_t*,lc3_ltpf_data_t*);
void lc3_mdct_forward(enum lc3_dt dt,enum lc3_srate sr,enum lc3_srate dst,const float*x,float*d,float*y){++task_mdct_calls;task_real_mdct_forward(dt,sr,dst,x,d,y);}
bool lc3_ltpf_analyse(enum lc3_dt dt,enum lc3_srate sr,lc3_ltpf_analysis_t*s,const int16_t*x,lc3_ltpf_data_t*d){++task_ltpf_calls;return task_real_ltpf_analyse(dt,sr,s,x,d);}
