/* hrd_audit.h - independent end-to-end HRD conformance checker for Annex-B streams.
 *
 * The audit reconstructs every HRD event from the delivered bitstream alone:
 * Annex-B start codes are split, NAL units are de-escaped, SPS/VUI and the
 * buffering-period / pic-timing SEIs are parsed, access units are delimited by
 * AUD NAL units and the four HRD clocks are rebuilt from the H.264 equations.
 * No x264 internal structure, bitstream helper or encoder statistic is used.
 */
#ifndef X264_HRD_AUDIT_H
#define X264_HRD_AUDIT_H

#ifdef __cplusplus
extern "C" {
#endif

struct x264_hrd_audit_result
{
    unsigned access_units;
    unsigned buffering_periods;
    unsigned filler_nals;
    unsigned reordered;
};

/* Audit an Annex-B bitstream against its encoder trace.
 *
 * Returns 0 only when the whole input is verified: every access unit in the
 * bitstream has exactly one matching trace row, every reconstructed clock lies
 * within 1e-7 s of the trace, and the CPB never underflows or overflows.
 * On any failure a negative value is returned and a line of the form
 *     HRD_MISMATCH au=N reason=...
 * is printed to stderr.  *result is zeroed before any work and only populated
 * once the full audit succeeds. */
int x264_hrd_audit_files( const char *annexb, const char *trace,
                          struct x264_hrd_audit_result *result );

#ifdef __cplusplus
}
#endif

#endif
