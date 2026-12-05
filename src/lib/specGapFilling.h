/* specGapFilling.h - header file for class with spectral gap filling coding methods
 * written by C. R. Helmrich, last modified in 2020 - see License.htm for legal notices
 *
 * The copyright in this software is being made available under the exhale Copyright License
 * and comes with ABSOLUTELY NO WARRANTY. This software may be subject to other third-
 * party rights, including patent rights. No such rights are granted under this License.
 *
 * Copyright (c) 2018-2021 Christian R. Helmrich, project ecodis. All rights reserved.
 */

#ifndef _SPEC_GAP_FILLING_H_
#define _SPEC_GAP_FILLING_H_

#include "exhaleLibPch.h"
#include "quantization.h"

// constants, experimental macro
#define SGF_LIMIT 2*INDEX_OFFSET
#define SGF_OPT_SHORT_WIN_CALC 1
#define SGF_SF_PEAK_SMOOTHING  1

// MDCT-domain gap filling class
class SpecGapFiller
{
private:

  // member variables
  uint16_t  m_1stGapFillSfb;
  int16_t   m_1stNonZeroSfb[8]; // one per window group, up to eight groups in grouping RDO

public:

  // constructor
  SpecGapFiller ();
  // destructor
  ~SpecGapFiller () { }
  // public functions
  uint16_t  getFirstGapFillSfb () const { return m_1stGapFillSfb; }
  uint8_t   getSpecGapFillParams (const SfbQuantizer& sfbQuantizer, const uint8_t* const quantMagn,
                                  const uint8_t numSwbShort, SfbGroupData& grpData /*modified*/,
                                  const unsigned nSamplesInFrame, const unsigned samplingRate,
                                  const unsigned sampRateBitSave, const uint8_t specFlat);

  // full state capture/reinstall for candidate trial encodings
  void snapshotState (std::vector <uint8_t>& state) const;
  void restoreState (const std::vector <uint8_t>& state);
}; // SpecGapFiller

#endif // _SPEC_GAP_FILLING_H_
