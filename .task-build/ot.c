#include <stdio.h>
#include "mixed_layout.h"
int main(){
  printf("tx_offset(sfb3,w0)=%d\n",mixed_short_tx_offset(3,0));
  printf("tx_natural(w0,jc0)=%d\n",mixed_short_compact_natural(0,0));
  return 0;
}
