#include "tools/hrd_audit.h"
#include <assert.h>
int main(int n,char **v){struct x264_hrd_audit_result r;assert(n==3);assert(x264_hrd_audit_files(v[1],v[2],&r)==0);assert(r.access_units>=48&&r.buffering_periods>=2&&r.filler_nals>0&&r.reordered>0);return 0;}
