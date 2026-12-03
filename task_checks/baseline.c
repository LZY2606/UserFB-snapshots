#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <uriparser/Uri.h>
int main(void) {
  UriUriA a = {0};
  char out[128];
  assert(uriParseSingleUriA(&a, "HTTPS://MANUAL.TEST/docs", NULL) == URI_SUCCESS);
  unsigned mask = 0;
  assert(uriNormalizeSyntaxMaskRequiredExA(&a, &mask) == URI_SUCCESS);
  assert((mask & URI_NORMALIZE_HOST) != 0);
  assert(uriNormalizeSyntaxExA(&a, mask) == URI_SUCCESS);
  assert(uriToStringA(out, &a, sizeof out, NULL) == URI_SUCCESS);
  assert(strcmp(out, "https://manual.test/docs") == 0);
  uriFreeUriMembersA(&a);
  puts("uriparser normalized the synthetic origin");
}
