#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sodium.h>
int main(void) {
  assert(sodium_init() >= 0);
  unsigned char *p = sodium_allocarray(3, 7);
  assert(p);
  memset(p, 0x75, 21);
  assert(sodium_mprotect_readonly(p) == 0);
  assert(p[20] == 0x75);
  assert(sodium_mprotect_readwrite(p) == 0);
  sodium_memzero(p,21);
  assert(sodium_is_zero(p,21));
  sodium_free(p);
  puts("libsodium protected, cleared and released a synthetic region");
}
