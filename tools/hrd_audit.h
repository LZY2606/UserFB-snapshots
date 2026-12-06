/*
 * hrd_audit.h - independent H.264 HRD / trace consistency auditor.
 *
 * The auditor parses an Annex-B H.264 stream on its own (start-code
 * splitting, emulation-prevention removal, SPS/VUI/HRD, buffering
 * period SEI and picture timing SEI), rebuilds the HRD arrival,
 * removal and display clocks from the signalled syntax and the real
 * on-disk access-unit costs, and compares the four exported timing
 * values against a per-AU trace file.  It never uses x264 internal
 * structures, the production bit writer or production statistics as
 * expected values.
 *
 * Return codes of x264_hrd_audit_files():
 *   0  all inputs were parsed and every check passed
 *  -1  the audit ran to completion but the stream/trace disagree
 *      (a HRD_MISMATCH line has been written to stderr)
 *  -2  the inputs could not be read or memory could not be allocated
 *      (a plain diagnostic has been written to stderr)
 */
#ifndef X264_HRD_AUDIT_H
#define X264_HRD_AUDIT_H

struct x264_hrd_audit_result
{
    unsigned access_units;       /* number of access units found */
    unsigned buffering_periods;   /* number of buffering-period SEI messages */
    unsigned filler_nals;        /* number of filler NAL units (type 12) */
    unsigned reordered;          /* AUs whose PTS display rank differs from AU order */
};

/*
 * Audit the Annex-B stream in @annexb against the trace text in @trace.
 * @result is zeroed on entry and only filled in when the whole audit
 * succeeds.  Returns 0 on success, a negative value otherwise.
 */
int x264_hrd_audit_files( const char *annexb, const char *trace,
                          struct x264_hrd_audit_result *result );

#endif /* X264_HRD_AUDIT_H */
