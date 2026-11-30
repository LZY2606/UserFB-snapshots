#include "task_support/scenario.h"
int main(){auto p=witness::make_project();auto x=witness::run(p,{.25F});witness::need(std::fabs(x-.25F)<1e-3F,"normal state");std::printf("EELY_STATE_NORMAL_OK x=%.6f\n",x);}
