/* Fixed API binding probe. This is a caller, not the requested solver. */
#include "ik/collision.h"
#include <math.h>
#include <stdio.h>
#define NEED(x) do{if(!(x)){fprintf(stderr,"API_CONSUMER_FAIL line=%d %s\n",__LINE__,#x);return 71;}}while(0)
int main(void){
 NEED(ik.init()==IK_OK);struct ik_solver_t*s=ik.solver.create(IK_FABRIK);NEED(s);
 struct ik_node_t*r=s->node->create(0),*c=s->node->create(1);NEED(r&&c);c->position.x=1;s->node->add_child(r,c);
 struct ik_effector_t*e=s->effector->create();NEED(e);s->effector->attach(e,c);e->target_position.x=1;
 ik.solver.set_tree(s,r);NEED(ik.solver.rebuild(s)==IK_OK);
 struct ik_collision_config cfg={0};cfg.lambda=1;cfg.tolerance=1e-6;cfg.max_iterations=8;
 struct ik_collision_report report={-1,-1,-1,-1,99};NEED(ik_collision_solve(s,&cfg,NULL,&report)==0);
 ikreal_t values[]={report.objective,report.max_violation,report.stationarity,report.complementarity};
 for(unsigned i=0;i<4;++i){NEED(isfinite(values[i]));NEED(fabs(values[i])<1e-7);}NEED(report.iterations==0);
 struct ik_node_t*nodes[]={r,c};
 for(unsigned n=0;n<2;++n){for(unsigned i=0;i<3;++i){NEED(isfinite(nodes[n]->position.f[i]));NEED(fabs(nodes[n]->position.f[i]-((n==1&&i==0)?1:0))<1e-7);}for(unsigned i=0;i<4;++i){NEED(isfinite(nodes[n]->rotation.f[i]));NEED(fabs(nodes[n]->rotation.f[i]-(i==3?1:0))<1e-7);}}
 ik.solver.destroy(s);ik.deinit();puts("IK_COLLISION_API_OK");return 0;
}
