#include "task_support/scenario.h"
int main(){auto p=witness::make_project();float a=witness::run(p,{.6F}),b=witness::run(p,{.5F,.1F});std::printf("EELY_EVENT_OBSERVED coarse=%.6f split=%.6f\n",a,b);witness::need(std::fabs(a-.5F)<1e-3F&&std::fabs(b-5.3F)<1e-3F,"starting discrepancy changed");puts("EELY_EVENT_STARTING_GAP_CONFIRMED");}
