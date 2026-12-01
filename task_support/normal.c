#include "anim.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static void need(int b,const char* s){if(!b){fprintf(stderr,"NORMAL_FAIL %s\n",s);exit(1);}}
static int near(float a,float b){return isfinite(a)&&isfinite(b)&&fabsf(a-b)<1e-4f;}
int main(void){
 struct anm_node root,child;float m[16],inv[16],local[16];
 need(anm_init_node(&root)==0&&anm_init_node(&child)==0,"init");anm_link_node(&root,&child);
 anm_set_position3f(&root,1,0,0,0);anm_set_position3f(&root,3,0,0,1000);
 anm_set_rotation_axis(&root,1.5707963267948966f,0,0,1,0);
 anm_set_position3f(&child,2,0,0,0);anm_set_position3f(&child,4,0,0,1000);
 anm_get_node_matrix(&child,local,500);need(near(local[12],3),"local");
 anm_get_matrix(&child,m,500);need(near(m[12],2)&&near(m[13],3),"world");
 need(near(m[0]+m[12],2)&&near(m[1]+m[13],4),"bound point");anm_get_inv_matrix(&child,inv,500);
 for(int c=0;c<4;c++)for(int r=0;r<4;r++){float v=0;for(int k=0;k<4;k++){need(isfinite(m[k*4+r])&&isfinite(inv[c*4+k]),"finite matrix");v+=m[k*4+r]*inv[c*4+k];}need(near(v,c==r?1:0),"inverse");}
 anm_eval(&root,500);for(int i=0;i<16;i++)need(near(child.matrix[i],m[i]),"prepass");
 anm_get_matrix(&child,m,250);need(near(m[12],1.5f)&&near(m[13],2.5f),"seek");
 anm_get_matrix(&child,m,500);need(near(m[12],2)&&near(m[13],3),"replay");
 anm_unlink_node(&root,&child);anm_destroy_node(&child);anm_destroy_node(&root);
 puts("LIBANIM_PRODUCTION_OK world=(2,3,0) bound_point=(2,4,0) inverse=identity prepass=match reverse=match");return 0;
}
