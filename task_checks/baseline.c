#include <assert.h>
#include <stdio.h>
#include "tommath.h"
int main(void) {
  mp_int a, b;
  assert(mp_init(&a) == MP_OKAY);
  assert(mp_init(&b) == MP_OKAY);
  mp_set_u32(&a, 155);
  mp_set_u32(&b, 155);
  assert(mp_cmp(&a, &b) == MP_EQ);
  mp_set_u32(&b, 156);
  assert(mp_cmp(&a, &b) == MP_LT);
  mp_clear(&a);
  mp_clear(&b);
  mp_int g, x, modulus, result;
  assert(mp_init_multi(&g, &x, &modulus, &result, NULL) == MP_OKAY);
  mp_set_u32(&g, 5); mp_set_u32(&x, 13); mp_set_u32(&modulus, 97);
  assert(mp_exptmod(&g, &x, &modulus, &result) == MP_OKAY);
  assert(mp_cmp_d(&result, 29) == MP_EQ);
  mp_clear_multi(&g, &x, &modulus, &result, NULL);
  puts("LibTomMath compared two in-memory synthetic magnitudes");
}
