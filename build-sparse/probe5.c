#include <stdio.h>
#include "matio.h"
int main(int c,char**v){mat_t*m=Mat_Open(v[1],0);matvar_t*x;
 while((x=Mat_VarReadNextInfo(m))){
  if(x->class_type==MAT_C_CELL&&x->data){size_t k=1;for(int d=0;d<x->rank;d++)k*=x->dims[d];
   for(size_t j=0;j<k;j++){matvar_t*cell=((matvar_t**)x->data)[j];
    if(cell){printf("cell%zu class=%d rank=%d dims=%p\n",j,cell->class_type,cell->rank,cell->dims);
      if(cell->rank>=2&&cell->dims)printf("   dim0=%zu dim1=%zu\n",cell->dims[0],cell->dims[1]);}}}
  Mat_VarFree(x);}Mat_Close(m);}
