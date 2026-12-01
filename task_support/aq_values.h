#ifndef TASK_AQ_VALUES_H
#define TASK_AQ_VALUES_H
/* Numerical checks for a fixed caller, not the production AQ algorithm. */
#include "motion/temporal_aq.h"
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdint.h>
static int task_aq_values_valid(const xvid_temporal_aq_stats_t *s,const double *u,const unsigned char *q,size_t count){
 if(!s||!u||!q||s->mb_count!=(int)count||!count)return 0;
 if(s->accepted<s->encoded||s->accepted-s->encoded>2||s->pending!=(int)(s->accepted-s->encoded))return 0;
 if(s->frame_index!=(s->encoded?(int64_t)s->encoded-1:-1))return 0;
 if(!isfinite(s->feedback_mass)||!isfinite(s->propagated_mass)||!isfinite(s->projection_cost))return 0;
 if(s->feedback_mass<0||s->propagated_mass<0||s->projection_cost<0)return 0;
 double sum=0;
 for(size_t i=0;i<count;++i){
  if(!isfinite(u[i]))return 0;
  if(s->encoded){if(u[i]<=0||q[i]<2||q[i]>31)return 0;if(i&&(abs((int)q[i]-(int)q[i-1])>2))return 0;}
  else if(u[i]!=0||q[i]!=0)return 0;
  sum+=u[i];
 }
 if(!isfinite(sum))return 0;
 if(!s->encoded)return s->feedback_mass==0&&s->propagated_mass==0&&s->projection_cost==0;
 double mass=(double)count+s->feedback_mass+s->propagated_mass;
 if(!isfinite(mass)||fabs(sum-mass)>1e-8*fmax(1.0,mass))return 0;
 return 1;
}
#endif
