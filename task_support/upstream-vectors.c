#include <strings.h>
#define main minimp3_upstream_arch_main
#include "../minimp3_test.c"
#undef main
int main(int argc, char **argv) {
#if defined(__arm__) || defined(__aarch64__) || defined(__PPC__)
    return main2(argc, argv);
#else
    return minimp3_upstream_arch_main(argc, argv);
#endif
}
