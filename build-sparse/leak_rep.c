/* Repeatedly open/read/close a set of files to surface leaks via heap growth. */
#include <stdio.h>
#include <stdlib.h>
#include "matio.h"

static void once(const char *path)
{
    mat_t *m = Mat_Open(path, MAT_ACC_RDONLY);
    if ( !m )
        return;
    matvar_t *v;
    while ( (v = Mat_VarReadNext(m)) )
        Mat_VarFree(v);
    Mat_Close(m);
}

int main(int argc, char **argv)
{
    for ( int it = 0; it < 200; it++ )
        for ( int a = 1; a < argc; a++ )
            once(argv[a]);
    return 0;
}
