/* hrd_audit_main.c - standalone command line front end for the HRD auditor.
 *
 * Usage: hrd_audit <stream.264> <trace.tsv>
 *   audit failure (mismatch)  -> exit 1
 *   any other runtime error   -> exit 2
 *   success                   -> one HRD_AUDIT_OK line, exit 0
 */
#include "hrd_audit.h"

#include <stdio.h>

int main( int argc, char **argv )
{
    struct x264_hrd_audit_result result;
    int rc;
    if( argc != 3 )
    {
        fprintf( stderr, "usage: %s <annex-b-stream> <trace-tsv>\n",
                 argc > 0 ? argv[0] : "hrd_audit" );
        return 2;
    }
    rc = x264_hrd_audit_files( argv[1], argv[2], &result );
    if( rc == 0 )
    {
        printf( "HRD_AUDIT_OK access_units=%u buffering_periods=%u filler_nals=%u reordered=%u\n",
                result.access_units, result.buffering_periods,
                result.filler_nals, result.reordered );
        return 0;
    }
    return rc < -1 ? 2 : 1;
}
