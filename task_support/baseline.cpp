#include "fixture.hpp"
int main(){make_fixture(".task-build/baseline.mp4");check_movie(".task-build/baseline.mp4",6,240);std::puts("BASELINE tracks=2 videoScale=25000 audioScale=48000 movieScale=1000");std::puts("BASELINE samples=6,6 duration=240 payload/time/chunk path OK; truncate API absent");}
