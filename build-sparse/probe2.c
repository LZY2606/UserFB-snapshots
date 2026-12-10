#include <stdio.h>
#include "matio.h"
int main(int c,char**v){
 mat_t*m=Mat_Open(v[1],0);
 size_t n; char**dir=Mat_GetDir(m,&n);
 for(size_t i=0;i<n;i++){matvar_t*x=Mat_VarRead(m,dir[i]);printf("Mat_VarRead(%s)=%p\n",dir[i],(void*)x);if(x){
   if(x->class_type==MAT_C_CELL&&x->data){size_t k=1;for(int d=0;d<x->rank;d++)k*=x->dims[d];
     for(size_t j=0;j<k;j++){matvar_t*cell=((matvar_t**)x->data)[j];printf(" cell%zu class=%d data=%p\n",j,cell?cell->class_type:-1,cell?cell->data:0);}}
   Mat_VarFree(x);}}
 Mat_Close(m);}
