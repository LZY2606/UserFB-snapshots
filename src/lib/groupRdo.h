/* groupRdo.h - offline short-window grouping rate-distortion optimization
 *
 * Read-only observation of the 128-candidate grouping search. The structures
 * are only populated while the offline grouping quality mode enabled via
 * exhaleSetShortGroupingRdo() is active. Recording observations never changes
 * the produced bit-stream; it is test/inspection support and is not part of the
 * public encoding ABI declared in include/exhaleDecl.h.
 *
 * Copyright (c) 2024 Christian R. Helmrich, project ecodis. All rights reserved.
 */

#ifndef _GROUP_RDO_H_
#define _GROUP_RDO_H_

#include "exhaleLibPch.h"

#define GROUP_RDO_NUM_MASKS     128 // all seven-bit scale_factor_grouping masks
#define GROUP_RDO_NUM_WINDOWS     8 // physical short windows per eight-short frame
#define GROUP_RDO_MAX_GROUPS      8
#define GROUP_RDO_MAX_SFB        15
#define GROUP_RDO_MAX_TNS_ORDER   4
#define GROUP_RDO_FRAME_SAMPLES 1024

// per-channel, per-candidate read-only observation
struct GroupRdoChannelObs
{
  uint8_t  tnsWindow[GROUP_RDO_NUM_WINDOWS]; // physical window with a TNS filter, 0..7, else 255
  uint8_t  tnsOrder[GROUP_RDO_NUM_WINDOWS];  // transmitted TNS filter order per physical window
  uint8_t  tnsLength[GROUP_RDO_NUM_WINDOWS]; // transmitted TNS filter length (SFBs) per physical window
  uint8_t  tnsCoefRes[GROUP_RDO_NUM_WINDOWS]; // coef_res (0: 3-bit, 1: 4-bit)
  int8_t   tnsCoeff[GROUP_RDO_NUM_WINDOWS][GROUP_RDO_MAX_TNS_ORDER]; // transmitted quantized TNS coeffs
  uint8_t  numTnsWindows; // number of physical windows carrying TNS filters
  uint8_t  maxSfb;         // transmitted max_sfb
  uint8_t  quantMag[GROUP_RDO_FRAME_SAMPLES];  // transmitted quantized magnitudes (grouped layout)
  int8_t   quantSign[GROUP_RDO_FRAME_SAMPLES]; // transmitted signs (-1, 0, +1, grouped layout)
  uint8_t  scaleFactors[GROUP_RDO_MAX_SFB * GROUP_RDO_MAX_GROUPS]; // transmitted internal scale indices
  uint16_t sfbOffsets[GROUP_RDO_MAX_SFB * GROUP_RDO_MAX_GROUPS + 1]; // grouped SFB offsets per group
  double   windowDist[GROUP_RDO_NUM_WINDOWS]; // D[c,w], normalized squared error per physical window
  double   channelDist;                        // sum of windowDist
};

// one evaluated grouping candidate
struct GroupRdoCandidateObs
{
  uint8_t  mask;                                  // seven-bit scale_factor_grouping mask
  uint8_t  groupLength[GROUP_RDO_MAX_GROUPS];     // window_group_length values
  uint8_t  numGroups;                             // number of groups, 1..8
  GroupRdoChannelObs channel[2];                  // mono uses channel[0] only
  uint32_t auBytes;                               // complete access-unit size in bytes
  double   distortion;                            // sum of D over all channels and windows
  double   rateCost;                              // lambda * 8 * auBytes
  double   cost;                                  // J = distortion + rateCost
};

// full record of one eight-short frame search
struct GroupRdoFrameObs
{
  uint32_t frameIndex;                            // encoder frame count of the coded frame
  uint8_t  numChannels;                           // 1 or 2
  uint8_t  numSwbShort;                           // number of short SFBs (14)
  uint16_t swbOffsets[16];                        // physical short-window SFB offsets
  uint8_t  winnerMask;                            // mask of the committed candidate
  uint32_t winnerIndex;                           // enumeration index of the winner
  uint8_t  enumOrder[GROUP_RDO_NUM_MASKS];        // mask enumeration order actually used
  int32_t  originalMdct[2][GROUP_RDO_FRAME_SAMPLES]; // pre-grouping physical MDCT per channel
  GroupRdoCandidateObs candidate[GROUP_RDO_NUM_MASKS];
};

// test-only controls (never enter the public encoding ABI)
struct GroupRdoControl
{
  bool     reverseEnumeration; // enumerate masks 127..0 instead of 0..127
  bool     restrictMask;       // evaluate only one mask (single-mask reference runs)
  uint8_t  onlyMask;           // mask to evaluate when restrictMask is set
};

// complete pre-grouping frame state; every candidate starts from an identical
// snapshot and only the committed winner leaves state behind
struct GroupRdoFrameSnapshot
{
  std::vector <int32_t>  mdct[2];
  std::vector <int32_t>  mdst[2];
  std::vector <uint8_t>  quantMag[2];
  std::vector <uint8_t>  coreElement[5]; // serialized CoreCoderData per element
  EntropyCoderState      entropy[2];
  BitStreamWriterState   writer;
  StereoProcessorState   stereo;
  std::vector <uint8_t>  specAnalyzer;
  std::vector <uint8_t>  bitAllocator;
  std::vector <uint8_t>  gapFiller;
  std::vector <uint8_t>  quantizer;
  int64_t                linPredictor[2 * MAX_PREDICTION_ORDER];
  uint32_t               specAnaCurr[USAC_MAX_NUM_CHANNELS];
  uint32_t               tempAnaCurr[USAC_MAX_NUM_CHANNELS];
  uint16_t               bandwidCurr[USAC_MAX_NUM_CHANNELS];
  uint16_t               bandwidPrev[USAC_MAX_NUM_CHANNELS];
  uint8_t                tempFlatPrev[USAC_MAX_NUM_CHANNELS];
  uint8_t                specFlatPrev[USAC_MAX_NUM_CHANNELS];
  uint8_t                perCorrHCurr[USAC_MAX_NUM_ELEMENTS];
  uint8_t                perCorrLCurr[USAC_MAX_NUM_ELEMENTS];
  uint16_t               sfbLoudMem[USAC_MAX_NUM_CHANNELS][26][32];
  uint32_t               rateFactor;
};

#endif // _GROUP_RDO_H_
