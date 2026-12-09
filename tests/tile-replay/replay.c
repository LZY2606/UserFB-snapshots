/* replay <file>...: open each FITS file, read the first image as int and
   print the CFITSIO status and a hash of the pixel values. */
#include <stdio.h>
#include <stdlib.h>
#include "fitsio.h"

int main(int argc, char **argv)
{
    int a;
    for (a = 1; a < argc; a++) {
        fitsfile *f; int st = 0, anynul = 0; long nx[2] = {0, 0}, n, i;
        unsigned long long h = 1469598103934665603ULL;
        int *buf;
        if (fits_open_image(&f, argv[a], READONLY, &st)) {
            printf("%s open-error status=%d\n", argv[a], st); fflush(stdout); continue;
        }
        fits_get_img_size(f, 2, nx, &st);
        n = nx[0] * nx[1];
        buf = calloc(n > 0 ? n : 1, sizeof(int));
        fits_read_img(f, TINT, 1, n, NULL, buf, &anynul, &st);
        if (st == 0) {
            for (i = 0; i < n; i++) { h ^= (unsigned int) buf[i]; h *= 1099511628211ULL; }
            printf("%s ok %ldx%ld hash=%016llx\n", argv[a], nx[0], nx[1], h);
        } else {
            printf("%s read-error status=%d\n", argv[a], st);
        }
        fflush(stdout);
        free(buf); st = 0; fits_close_file(f, &st);
    }
    return 0;
}
