#if !defined(_rc_oracle_H)
# define _rc_oracle_H (1)

/*Independent numerical reference for the libtheora rate controller.
  The functions declared here recompute expected state with their own
  accumulators.  They never call oc_enc_select_qi(), oc_enc_update_rc_state(),
  oc_enc_rc_2pass_in()/out(), nor do they re-use the production sliding-window
  or feedback loops.

  Fixed-point conventions used below (mirroring the codec's documented
  representation, not its implementation):

    * A Q57 value is a signed 64-bit number with 57 fractional bits, i.e. one
      unit of 1.0 is 1<<57.  Binary logarithms of scale factors and the rate
      model target quantizer are carried in this format.
    * A Q24 value is a signed 32-bit (or, where noted, 64-bit) number with 24
      fractional bits; one unit of 1.0 is 1<<24.
    * rc.log_scale[] is a Q57 binary logarithm.  The per-frame metrics
      (oc_frame_metrics.log_scale) are Q24 binary logarithms.
    * exp[] are Q8 exponents: the rate model maps a change of one octave in
      the target quantizer to 2**(exp/256) octaves of rate.
    * bits_per_frame, fullness, target, max and rate_bias are plain bit
      counts (not fixed point).

  Rounding and saturation:

    * oc_bexp_q24() below converts a Q24 logarithm to a Q24 scale and
      saturates to 0x7FFFFFFFFFFF when the logarithm is >= 23<<24 (or when the
      CORDIC exponential saturates).  It is the same scalar conversion the
      codec documents; only the conversion is shared.
    * q57_to_q24() rounds by adding 1<<32 before shifting right by 33 and
      clamps to the signed 32-bit range.
    * The rate model clamps its resulting log scale to Q57(16).  A frame with
      no coded bits is assigned log scale Q57(-64) by convention.
*/

#include <stddef.h>
#include <theora/theoraenc.h>
#include "encint.h"
#include "task_support/check.h"

#define RC_ORACLE_MAX_RECORDS (4096)

/*Rate-control scalar helpers, all independently evaluated.

  rc_oracle_bits_per_frame: target_bitrate*fps_denominator/fps_numerator,
    clamped to [32,0x400000000000].
  rc_oracle_buffer_max: bits_per_frame*buf_delay.
  rc_oracle_buffer_target: half the maximum plus a quarter frame of bits per
    frame for each frame in min(keyframe_frequency_force,buf_delay).
  rc_oracle_buf_delta: the bit supply credited when a frame with _dup_count
    display duplicates is committed; the frame itself plus every duplicate
    displayed at the same time is one frame period of supply.
  rc_oracle_fullness_update: independent fullness accumulator.  A trial update
    is not committed at all (the function is not used for trials).  Drain and
    overflow are capped only when the corresponding flag is set.
  rc_oracle_model_log_scale_q57: the per-frame complexity model.
  rc_oracle_predicted_bits: the bits that oc_enc_select_qi() predicts for the
    next frame from the current low-pass scale and the selected target.*/
ogg_int64_t rc_oracle_bits_per_frame(const th_info *_info);
ogg_int64_t rc_oracle_buffer_max(ogg_int64_t _bits_per_frame,int _buf_delay);
ogg_int64_t rc_oracle_buffer_target(ogg_int64_t _bits_per_frame,int _buf_delay,
 unsigned _keyframe_frequency_force);
ogg_int64_t rc_oracle_buf_delta(ogg_int64_t _bits_per_frame,
 unsigned _dup_count);
ogg_int64_t rc_oracle_fullness_update(ogg_int64_t _fullness,
 ogg_int64_t _buf_delta,long _bits,int _cap_overflow,int _cap_underflow,
 ogg_int64_t _max);
ogg_int32_t rc_oracle_q57_to_q24(ogg_int64_t _v);
ogg_int64_t rc_oracle_bexp_q24(ogg_int32_t _log_scale);
ogg_int64_t rc_oracle_model_log_scale_q57(long _bits,int _qti,
 ogg_int64_t _log_qtarget,unsigned _exp,ogg_int64_t _log_npixels);
ogg_int64_t rc_oracle_predicted_bits(ogg_int64_t _log_cur_scale_q57,
 ogg_int64_t _log_npixels,ogg_int64_t _log_qtarget,unsigned _exp);


/*One frame record from a real pass-1 stream, decoded independently.*/
typedef struct rc_oracle_record{
  unsigned    frame_type;
  unsigned    dup_count;
  ogg_int32_t log_scale;
  unsigned    activity_avg;
}rc_oracle_record;

/*A fully parsed pass-1 stream: the summary header and every frame record.
  The header's totals are checked against the records by the parser.*/
typedef struct rc_oracle_pass1{
  ogg_uint32_t    frames_total[3];
  int             exp[2];
  ogg_int64_t     scale_sum[2];
  size_t          nrecords;
  rc_oracle_record records[RC_ORACLE_MAX_RECORDS];
}rc_oracle_pass1;

/*The window state implied by a pass-1 record sequence after the first
  _committed+1 frames have been committed (_committed == -1 before any frame).
  The window starts at the display time of the next frame and extends forward
  until _buf_delay display instants (counting duplicates) are covered or the
  file ends.  frames_left counts every not-yet-committed frame, while nframes
  and scale_sum cover only the window.*/
typedef struct rc_oracle_window{
  int          window0;
  int          window_end;
  int          nframes[3];
  ogg_uint32_t frames_left[3];
  ogg_int64_t  scale_sum[2];
  int          nrecords;
}rc_oracle_window;

/*Parse and independently validate a pass-1 stream (summary header followed by
  12-byte records).  Returns 0 on success, non-zero on malformed input.*/
int rc_oracle_pass1_parse(const unsigned char *_data,size_t _bytes,
 rc_oracle_pass1 *_p1);

/*Recompute the expected window from the parsed records.*/
void rc_oracle_window_at(const rc_oracle_pass1 *_p1,long _committed,
 int _buf_delay,rc_oracle_window *_win);

/*Record a numeric deviation.  Prints one RC_MISMATCH line with the group,
  frame number, field name, expected and actual values.  Returns non-zero when
  they match so that it can be wrapped directly in TASK_CHECK().*/
int rc_oracle_expect(const char *_group,int _frame,const char *_field,
 long long _expected,long long _actual);

#define RC_EXPECT(group,frame,field,expected,actual) \
 TASK_CHECK(rc_oracle_expect((group),(frame),(field), \
  (long long)(expected),(long long)(actual)))

#endif
