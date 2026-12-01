/*!
 * \file rc_window_oracle.h
 *
 * Independent bookkeeping oracle for the OpenH264 peak-rate control windows.
 *
 * The oracle keeps its own ledgers, driven only by boundary events, per-layer
 * income and actual encoded expenditure. It never calls the production window
 * update, skip-decision or skip-settlement functions and does not copy their
 * control flow; the expectations below are derived from the documented
 * 5000ms / 2500ms window semantics and the production rounding rules.
 *
 * This header is force-included into the normal build as well, so it only
 * pulls in standard / public API headers and keeps every name in the rcwindow
 * namespace. Internal-context access lives in rc_window_oracle.cpp.
 */
#ifndef RC_WINDOW_ORACLE_H_
#define RC_WINDOW_ORACLE_H_

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "codec_api.h"
#include "codec_app_def.h"

// Forward declaration at global scope; the real WelsEnc namespace is extended
// later when internal headers are pulled in by the implementation only.
namespace WelsEnc { struct TagWelsEncCtx; }

namespace rcwindow {

// Window geometry of the current implementation (ms). These are deliberately
// the fixed 5000ms period with a 2500ms shifted window, not idealised sliding
// one-second windows.
static const int kWindowMs = 5000;
static const int kHalfWindowMs = 2500;
static const int kEvenWindow = 0;
static const int kOddWindow = 1;

// Signed division with half-denominator rounding, mirroring WELS_DIV_ROUND.
// Implemented independently for int64 ledger values.
int64_t DivRound (int64_t x, int64_t y);
int64_t Max64 (int64_t a, int64_t b);

// One production NAL after Annex-B start-code parsing.
struct NalRecord {
  int nal_type;
  int did;          // dependency id parsed from SVC extension header, else 0
  int byte_length;  // includes start code
};

struct LayerAuRecord {
  int did;
  int temporal_id;
  int layer_type;       // NON_VIDEO_CODING_LAYER / VIDEO_CODING_LAYER
  int frame_type;       // EVideoFrameType
  int total_bytes;      // sum of NAL lengths of this SLayerBSInfo
  std::vector<NalRecord> nals;
};

struct FrameParseRecord {
  long long timestamp;
  int frame_type;
  int au_bytes;
  std::vector<LayerAuRecord> layers;
  int parameter_set_nals;
  int prefix_nals;
  int slice_nals;
};

// Independent ledger of one dependency layer.
struct LayerLedger {
  int did;

  int32_t bits_per_frame;
  int32_t max_bits_per_frame;
  int32_t buffer_size_skip;
  int32_t max_spatial_bitrate;

  int64_t target_fullness;       // iBufferFullnessSkip
  int64_t max_fullness[2];       // iBufferMaxBRFullness[EVEN/ODD]
  bool need_shift_check[2];      // bNeedShiftWindowCheck[EVEN/ODD]

  int32_t remaining_bits;
  int32_t pred_frame_bit;
  int32_t frame_dq_bits;
  int32_t continual_skip;
  int32_t total_skip;            // iSkipFrameNum
  int32_t vgop_skip;             // iSkipFrameInVGop
  bool skip_flag;
};

// Independent model of the staggered windows plus per-layer ledgers.
class WindowOracle {
 public:
  WindowOracle() : spatial_num_(0), simulcast_(false), frame_skip_enabled_(true),
    refresh_(false), shift_reset_(false), start_ts_(0), current_ts_(0),
    interval_(0), interval_shift_(0) {}

  void Configure (int spatial_num, bool simulcast, bool frame_skip_enabled);
  void AddLayer (int did, int32_t bits_per_frame, int32_t max_bits_per_frame,
                 int32_t buffer_size_skip, int32_t max_spatial_bitrate);

  // Boundary event, counterpart of UpdateMaxBrCheckWindowStatus().
  void WindowEvent (long long timestamp_ms);
  // Income event for a layer that was really encoded (dq bits > 0).
  void EncodedIncome (int did, int32_t frame_dq_bits);
  // A picture-init event resets the continuous skip counter.
  void PictureInit (int did);
  // WelsRcCheckFrameStatus decided this layer participates in a frame skip.
  void MarkFrameSkipped (int did);
  // Settlement of one participating layer when a frame is skipped.
  void SkipSettlement (int did);
  // Allocation is observed from production in full-pipeline tests; the oracle
  // still owns every subsequent delta on remaining_bits.
  void ObserveAllocation (int did, int32_t remaining_after_allocation);
  void ObserveVgopReset (int did);
  // Seed runtime values already produced by the priming frame.
  void ObserveInitial (int did, int32_t remaining_bits, int32_t pred_frame_bit,
                       int32_t frame_dq_bits);

  // Independent skip decision for one layer (max-br judge plus target judge).
  bool PredictLayerSkip (int did) const;
  // SVC: any participating layer triggers a whole-frame skip.
  bool PredictSvcFrameSkip() const;

  const LayerLedger& Ledger (int did) const;
  int Interval() const { return interval_; }
  int IntervalShift() const { return interval_shift_; }
  bool Refresh() const { return refresh_; }
  bool ShiftReset() const { return shift_reset_; }
  long long StartTs() const { return start_ts_; }
  long long CurrentTs() const { return current_ts_; }

 private:
  LayerLedger& MutableLedger (int did);
  int IndexOf (int did) const;

  int spatial_num_;
  bool simulcast_;
  bool frame_skip_enabled_;
  bool refresh_;
  bool shift_reset_;
  int64_t start_ts_;
  int64_t current_ts_;
  int32_t interval_;
  int32_t interval_shift_;
  std::vector<LayerLedger> layers_;
};

// Print the first deviation in the fixed machine-checked format.
void ReportMismatch (const char* group, long long timestamp_ms, int did,
                     const char* field, int64_t expected, int64_t actual);

// Read-only access to the internal encoder context. The implementation uses
// the private-to-public observation trick that is never part of normal
// production builds.
WelsEnc::TagWelsEncCtx* ProbeContext (ISVCEncoder* encoder);

// Snapshot of the production RC state for one layer.
struct ProductionLayerState {
  int did;
  int64_t target_fullness;
  int64_t max_fullness[2];
  bool need_shift_check[2];
  int32_t remaining_bits;
  int32_t pred_frame_bit;
  int32_t frame_dq_bits;
  int32_t continual_skip;
  int32_t total_skip;
  int32_t vgop_skip;
  int32_t bits_per_frame;
  int32_t max_bits_per_frame;
  int32_t buffer_size_skip;
  int32_t max_spatial_bitrate;
  int32_t average_qp;
  bool skip_flag;
};

struct ProductionWindowState {
  int32_t interval;
  int32_t interval_shift;
  bool refresh;
  bool shift_reset;
  int64_t start_ts;
  int64_t current_ts;
};

// Observation points; all read-only, no production state is mutated here.
ProductionWindowState ReadWindowState (ISVCEncoder* encoder);
ProductionLayerState ReadLayerState (ISVCEncoder* encoder, int did);
int ReadSpatialNum (ISVCEncoder* encoder);
bool ReadSimulcast (ISVCEncoder* encoder);
bool ReadFrameSkipEnabled (ISVCEncoder* encoder);

// Compare every field of one layer; reports the first deviation and returns
// false on mismatch.
bool CompareLayerState (const char* group, long long timestamp_ms,
                        const WindowOracle& oracle, int did,
                        const ProductionLayerState& actual);
bool CompareWindowState (const char* group, long long timestamp_ms,
                         const WindowOracle& oracle,
                         const ProductionWindowState& actual);

// Parse the Annex-B access unit into per-layer NAL records and tally the
// parameter-set / prefix / slice NALs separately.
FrameParseRecord ParseAccessUnit (const SFrameBSInfo& info);

// Deterministic I420 content: moving texture, a static band and a complexity
// jump after a chosen frame index.
void FillI420Frame (std::vector<unsigned char>& plane, int width, int height,
                    int frame_index, int complexity_jump_frame);

// Parameter builders for the scoped configuration.
void BuildMainSvcParam (SEncParamExt& param, int base_width, int base_height,
                        int enh_width, int enh_height, int base_bitrate,
                        int base_max_bitrate, int enh_bitrate,
                        int enh_max_bitrate, float frame_rate);
void BuildSimulcastParam (SEncParamExt& param, int base_width, int base_height,
                          int enh_width, int enh_height, int base_bitrate,
                          int base_max_bitrate, int enh_bitrate,
                          int enh_max_bitrate, float frame_rate);
void BuildSingleLayerParam (SEncParamExt& param, int width, int height,
                            int bitrate, int max_bitrate, float frame_rate);

// Filter an SVC access unit down to one dependency id (counterpart of the
// test-bed ExtractDidNal, implemented locally from the NAL headers).
std::vector<unsigned char> ExtractDependency (const SFrameBSInfo& info,
    int target_did);

}  // namespace rcwindow

#endif  // RC_WINDOW_ORACLE_H_
