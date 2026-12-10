#include <stdio.h>
#include "matio.h"
int main(int c,char**v){mat_t*m=Mat_Open(v[1],0);matvar_t*x;
 while((x=Mat_VarReadNext(m))){
  if(x->class_type==MAT_C_CELL&&x->data){size_t k=1;for(int d=0;d<x->rank;d++)k*=x->dims[d];
   for(size_t j=0;j<k;j++){matvar_t*cell=((matvar_t**)x->data)[j];
    if(cell&&cell->class_type==MAT_C_SPARSE){printf("cell%zu SPARSE data=%p\n",j,cell->data);
      if(cell->data){mat_sparse_t*s=cell->data;printf(" nir=%u njc=%u ndata=%u ir=%p jc=%p\n",s->nir,s->njc,s->ndata,s->ir,s->jc);}}}}
  Mat_VarFree(x);}Mat_Close(m);}
