#include <stdio.h>
#include "matio.h"
int main(int c,char**v){mat_t*m=Mat_Open(v[1],0);matvar_t*x;
while((x=Mat_VarReadNext(m))){printf("top class=%d rank=%d data=%p name=%s\n",x->class_type,x->rank,x->data,x->name?:"");
 if(x->class_type==MAT_C_CELL&&x->data){size_t n=1;for(int d=0;d<x->rank;d++)n*=x->dims[d];for(size_t i=0;i<n;i++){matvar_t*cell=((matvar_t**)x->data)[i];printf(" cell%zu class=%d data=%p\n",i,cell?cell->class_type:-1,cell?cell->data:0);}}
 Mat_VarFree(x);}Mat_Close(m);}
