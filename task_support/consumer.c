#include "anim.h"
#include "timeline.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static void need(int b,const char* s){if(!b){fprintf(stderr,"TIMELINE_CONSUMER_REJECTED %s\n",s);exit(7);}}
static void finite_values(const float* a,int n){for(int i=0;i<n;i++)need(isfinite(a[i]),"FINITE_OUTPUT");}
static int near(float a,float b){return isfinite(a)&&isfinite(b)&&fabsf(a-b)<1e-4f;}
int main(void){struct anm_node root,child;float p[3],r[4],s[3],m[16],inv[16],local[16];
 need(anm_init_node(&root)==0&&anm_init_node(&child)==0,"init");anm_link_node(&root,&child);
 for(int a=0;a<2;a++){
  if(a){need(anm_add_animation(&root)>=0,"add");need(anm_use_animation(&root,1)==0,"select");}
  anm_set_position3f(&root,10*a,0,0,0);anm_set_position3f(&root,10*a+1+a,0,0,1000);
  anm_set_position3f(&child,0,1+a,0,0);
  anm_set_rotation_axis(&root,a?.5f:-.5f,0,0,1,0);anm_set_rotation_axis(&child,a?.5f:-.5f,0,0,1,0);
 }
 need(anm_use_animation(&root,0)==0,"initial legacy");
 struct anm_timeline* t=anm_timeline_create(&root,0,0);need(t!=NULL,"create");
 struct anm_timeline_event e={.start=0,.duration=1000,.offset=0,.animation=1};
 need(anm_timeline_replace(t,&e,1)==0,"replace");
 anm_get_node_position(&root,p,500);anm_get_node_rotation(&root,r,500);anm_get_node_scaling(&root,s,500);
 finite_values(p,3);finite_values(r,4);finite_values(s,3);need(near(p[0],5.75f)&&near(p[1],0)&&near(p[2],0),"position");
 need(near(r[0],0)&&near(r[1],0)&&near(r[2],0)&&near(fabsf(r[3]),1),"rotation");for(int i=0;i<3;i++)need(near(s[i],1),"scale");
 anm_get_node_matrix(&child,local,500);anm_get_matrix(&child,m,500);anm_get_inv_matrix(&child,inv,500);
 finite_values(local,16);finite_values(m,16);finite_values(inv,16);
 need(near(local[12],0)&&near(local[13],1.5f)&&near(m[12],5.75f)&&near(m[13],1.5f),"hierarchy");
 for(int c=0;c<4;c++)for(int row=0;row<4;row++){float v=0;for(int k=0;k<4;k++)v+=m[k*4+row]*inv[c*4+k];need(near(v,c==row?1:0),"inverse");}
 anm_eval(&root,500);finite_values(root.matrix,16);finite_values(child.matrix,16);for(int i=0;i<16;i++)need(near(child.matrix[i],m[i]),"prepass");
 struct anm_timeline_kinematics motion;
 need(anm_timeline_get_kinematics(t,&child,500,+1,&motion)==0,"kinematics");
 finite_values(motion.position,3);finite_values(motion.rotation,4);finite_values(motion.scale,3);
 finite_values(motion.linear_velocity,3);finite_values(motion.angular_velocity,3);finite_values(motion.scale_velocity,3);
 finite_values(motion.world,16);finite_values(motion.world_derivative,16);
 need(near(motion.position[0],0)&&near(motion.position[1],1.5f)&&near(motion.position[2],0),"motion pose");
 need(near(motion.linear_velocity[0],0)&&near(motion.linear_velocity[1],1)&&near(motion.linear_velocity[2],0),"linear velocity");
 for(int i=0;i<3;i++)need(near(motion.angular_velocity[i],i==2?1:0)&&near(motion.scale_velocity[i],0)&&near(motion.scale[i],1),"motion stable");
 need(near(motion.rotation[0],0)&&near(motion.rotation[1],0)&&near(motion.rotation[2],0)&&near(fabsf(motion.rotation[3]),1),"motion rotation");
 for(int i=0;i<16;i++){need(near(motion.world[i],m[i]),"motion world");need(near(motion.world_derivative[i],i==1?2.0f:i==4?-2.0f:i==12?10.5f:i==13?1.0f:0.0f),"world derivative");}
 anm_timeline_destroy(t);anm_get_matrix(&child,m,500);finite_values(m,16);need(near(m[12],.5f+sinf(.5f))&&near(m[13],cosf(.5f)),"detach");anm_timeline_destroy(NULL);
 anm_unlink_node(&root,&child);anm_destroy_node(&child);anm_destroy_node(&root);puts("TIMELINE_API_CONSUMER_OK");return 0;}
