#include "fixture.hpp"
int main(int argc,char**argv){need(argc==2,"example output path");check_movie(argv[1],3,120);std::puts("EXAMPLE current output samples=3,3 duration=120 payload/time OK");}
