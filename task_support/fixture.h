#ifndef SP_STARTER_FIXTURE_H
#define SP_STARTER_FIXTURE_H
#include <stddef.h>
/* mode=0: Baseline I_PCM/P-skip textured reference; mode=1: zero SP switch. */
size_t starter_stream(unsigned char *dst, size_t cap, int mode);
unsigned char starter_sample(size_t offset, int mode);
#endif
