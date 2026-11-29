#include "ik/ik.h"
#include <math.h>
#include <stdio.h>
int main(void){
 if(ik.init()!=IK_OK)return 1;
 struct ik_solver_t*s=ik.solver.create(IK_FABRIK);if(!s)return 2;
 struct ik_node_t*r=s->node->create(0),*c=s->node->create(1);if(!r||!c)return 3;
 c->position.x=1;s->node->add_child(r,c);struct ik_effector_t*e=s->effector->create();if(!e)return 4;
 s->effector->attach(e,c);e->target_position.x=.6;e->target_position.y=.8;
 ik.solver.set_tree(s,r);if(ik.solver.rebuild(s)!=IK_OK)return 5;
 s->max_iterations=20;s->tolerance=1e-6;int result=ik.solver.solve(s);
 if(result<0)return 6;
 for(int i=0;i<3;++i)if(!isfinite(c->position.f[i]))return 7;
 for(int i=0;i<4;++i)if(!isfinite(r->rotation.f[i]))return 8;
 /* Local position rotates with root: solved chain direction is represented by root rotation. */
 ik_vec3_t world=c->position;ik.quat.normalize(r->rotation.f);ik.vec3.rotate(world.f,r->rotation.f);
 if(!isfinite(world.x)||!isfinite(world.y)||fabs(world.x-.6)>1e-5||fabs(world.y-.8)>1e-5)return 9;
 printf("BASELINE_FABRIK_OK tip=%.6f,%.6f local_length=%.6f\n",world.x,world.y,sqrt(c->position.x*c->position.x+c->position.y*c->position.y+c->position.z*c->position.z));
 ik.solver.destroy(s);ik.deinit();return 0;
}
