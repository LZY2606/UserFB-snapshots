#include <stdio.h>
#include "matio.h"
int main(int c,char**v){
 mat_t*m=Mat_Open(v[1],0);
 matvar_t*x;
 while((x=Mat_VarReadNextInfo(m))){
   printf("info: class=%d rank=%d\n",x->class_type,x->rank);
   /* emulate internal full read via Mat_VarReadDataAll */
   int rc=Mat_VarReadDataAll(m,x);
   printf("ReadDataAll rc=%d data=%p class=%d\n",rc,x->data,x->class_type);
   if(x->class_type==MAT_C_CELL&&x->data){size_t k=1;for(int d=0;d<x->rank;d++)k*=x->dims[d];
     for(size_t j=0;j<k;j++){matvar_t*cell=((matvar_t**)x->data)[j];printf("  cell%zu=%p class=%d data=%p\n",j,(void*)cell,cell?cell->class_type:-1,cell?cell->data:0);}}
   Mat_VarFree(x);
 }
 Mat_Close(m);}
