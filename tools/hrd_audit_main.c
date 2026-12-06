/*
 * hrd_audit_main.c - command line front-end for the independent HRD
 * auditor.
 *
 * Usage: hrd_audit <annexb.264> <trace.tsv>
 *
 * Exit status:
 *   0  every check passed and HRD_AUDIT_OK was printed
 *   1  the stream/trace failed an audit check (HRD_MISMATCH on stderr)
 *   2  usage, I/O or internal runtime error
 */
#include "tools/hrd_audit.h"

#include <stdio.h>
#include <string.h>

int main( int argc, char **argv )
{
    if( argc != 3 )
    {
        fprintf( stderr, "usage: %s <annexb.264> <trace.tsv>\n",
                 argc > 0 ? argv[0] : "hrd_audit" );
        return 2;
    }

    struct x264_hrd_audit_result result;
    int rc = x264_hrd_audit_files( argv[1], argv[2], &result );
    if( rc == 0 )
    {
        printf( "HRD_AUDIT_OK access_units=%u buffering_periods=%u filler_nals=%u reordered=%u\n",
                result.access_units, result.buffering_periods,
                result.filler_nals, result.reordered );
        return 0;
    }
    if( rc == -1 )
    {
        /* The library already printed the HRD_MISMATCH line. */
        return 1;
    }
    fprintf( stderr, "hrd_audit: internal/runtime error (code %d)\n", rc );
    return 2;
}
