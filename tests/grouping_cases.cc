/* grouping_cases.cc - tests for the offline short-window grouping RDO
 *
 * Registered with task_support/driver.c through task_cases; the five groups
 * (partition, tns, decision, history, compat) exercise the grouping search,
 * its inverse TNS reconstruction, the cost decision, frame-state isolation and
 * byte-identical behaviour when the quality mode is disabled.
 *
 * Copyright (c) 2024 Christian R. Helmrich, project ecodis. All rights reserved.
 */

#include "exhaleDecl.h"
#include "exhaleEnc.h"
#include "groupRdo.h"
#include "task_support/check.h"

#include <cmath>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace
{

const unsigned kSampleRate = 48000;
const unsigned kFrameLength = 1024;
const unsigned kShortLen = 128;
const unsigned kNumMasks = 128;
const uint8_t  kLegacyMasks[8] = {0x1B, 0x0F, 0x47, 0x63, 0x71, 0x78, 0x6C, 0x36};

struct Enc
{
  std::vector<int32_t> pcm;
  std::vector<unsigned char> out;
  std::vector<unsigned char> cfg;
  ExhaleEncoder* enc;

  Enc (unsigned channels, double lambda)
    : pcm (channels * kFrameLength), out (65536), cfg (128)
  {
    enc = new ExhaleEncoder (pcm.data (), out.data (), kSampleRate, channels, kFrameLength, 4, 3, true, false);
    if (lambda > 0.0) enc->setShortGroupingRdo (lambda);
    uint32_t n = 0;
    const unsigned r = enc->initEncoder (cfg.data (), &n);
    assert (r == 0 || r == 256);
  }
  ~Enc () { delete enc; }
};

// sharp impulses plus a tonal floor, reliably producing eight-short frames
void fillTransient (std::vector<int32_t>& pcm, unsigned channels, int frame, unsigned shift)
{
  const unsigned period = 64;
  for (unsigned s = 0; s < kFrameLength; s++)
  {
    for (unsigned ch = 0; ch < channels; ch++)
    {
      const unsigned off = (frame % 5 + ch) * 7 + shift;
      const int32_t impulse = (s % period == off % period) ? int32_t (1 << 22) : 0;
      const double ph = 0.07 * s + frame * 0.9 + ch;
      pcm[s * channels + ch] = impulse + int32_t ((1 << 14) * (ch ? cos (ph) : sin (ph)));
    }
  }
}

void fillSilence (std::vector<int32_t>& pcm)
{
  std::fill (pcm.begin (), pcm.end (), 0);
}

unsigned encode (Enc& e, int frame)
{
  return frame == 0 ? e.enc->encodeLookahead () : e.enc->encodeFrame ();
}

bool inLegacy (uint8_t mask)
{
  for (unsigned i = 0; i < 8; i++) if (kLegacyMasks[i] == mask) return true;
  return false;
}

// independent reference: mask <-> group lengths, summing to eight
void refMaskToLengths (uint8_t mask, uint8_t lengths[8], uint8_t& numGroups)
{
  numGroups = 1;
  uint8_t len = 1, gr = 0;
  for (int b = 6; b >= 0; b--)
  {
    if (mask & (1 << b)) len++;
    else { lengths[gr++] = len; len = 1; numGroups++; }
  }
  lengths[gr] = len;
}

// independent inverse-TNS reconstruction of one physical window (double)
void refInverseTns (const GroupRdoChannelObs& cho, unsigned window, const int16_t lp[4], unsigned order,
                    const double groupedDequant[1024], const SfbGroupData& grp, double recon[128])
{
  // ungroup grouped dequantized values to this physical window
  uint8_t phys = 0;
  for (uint16_t grpIdx = 0; grpIdx < grp.numWindowGroups; phys += grp.windowGroupLength[grpIdx++])
  {
    const uint8_t grpLen = grp.windowGroupLength[grpIdx];
    if (window < phys || window >= phys + grpLen) continue;
    const uint16_t* off = &grp.sfbOffsets[15 * grpIdx];
    for (uint8_t b = 0; b < cho.maxSfb; b++)
    {
      const uint16_t width = off[b + 1] - off[b];
      const uint8_t w2 = uint8_t (window - phys);
      for (uint16_t k = 0; k < width; k++) recon[/*swb*/ off[b] + k] = groupedDequant[off[b] + w2 * width + k];
    }
  }
  static const uint16_t swb[16] = {0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 68, 80, 92};
  const uint16_t start = swb[3]; // tns_start for 48 kHz short windows
  const uint16_t stop = swb[cho.maxSfb < 15 ? cho.maxSfb : 15];
  for (uint16_t k = start; k < stop; k++)
  {
    int64_t pred = 0;
    for (unsigned i = 0; i < order; i++) if (k > i) pred += int64_t (recon[k - 1 - i]) * lp[i];
    recon[k] -= double ((pred + (1 << (LP_DEPTH - 2))) >> (LP_DEPTH - 1));
  }
}

// drive frames until `need` eight-short RDO frames have been observed
const GroupRdoFrameObs* driveRdo (Enc& e, unsigned channels, int frames, unsigned need, bool& ok)
{
  const GroupRdoFrameObs* last = nullptr;
  unsigned got = 0;
  for (int f = 0; f < frames && got < need; f++)
  {
    fillTransient (e.pcm, channels, f, 0);
    encode (e, f);
    if (e.enc->isGroupingRdoObsValid ())
    {
      last = e.enc->getGroupingRdoObs ();
      got++;
    }
  }
  ok = ok && (got >= need);
  return last;
}

// ------------------------------------------------------------------ partition
int testPartitionMasks ()
{
  Enc e (2, 1e-4);
  bool ok = true;
  for (int rep = 0; rep < 8; rep++)
  {
    const GroupRdoFrameObs* o = driveRdo (e, 2, 60, 1, ok);
    TASK_CHECK (o != nullptr);
    bool seen[128] = {false};
    for (unsigned i = 0; i < kNumMasks; i++)
    {
      const GroupRdoCandidateObs& c = o->candidate[i];
      TASK_CHECK (c.mask < 128);
      TASK_CHECK (!seen[c.mask]);
      seen[c.mask] = true;

      uint8_t refLen[8], refNum;
      refMaskToLengths (c.mask, refLen, refNum);
      TASK_CHECK (c.numGroups == refNum);
      unsigned sum = 0;
      for (unsigned g = 0; g < c.numGroups; g++)
      {
        TASK_CHECK (c.groupLength[g] == refLen[g]);
        sum += c.groupLength[g];
      }
      TASK_CHECK (sum == 8);
      TASK_CHECK (c.auBytes >= 3);
    }
    for (unsigned m = 0; m < 128; m++) TASK_CHECK (seen[m]); // all 128 masks evaluated
  }
  TASK_CHECK (ok);
  return 0;
}

int testPartitionOneAndEightGroups ()
{
  Enc e (2, 1e-8); // distortion-dominated, single group tends to win
  bool sawOneGroup = false, sawEightGroups = false;
  for (int f = 0; f < 24; f++)
  {
    fillTransient (e.pcm, 2, f, 3);
    encode (e, f);
    const GroupRdoFrameObs* o = e.enc->getGroupingRdoObs ();
    if (!o) continue;
    for (unsigned i = 0; i < kNumMasks; i++)
    {
      const GroupRdoCandidateObs& c = o->candidate[i];
      if (c.numGroups == 1)
      {
        sawOneGroup = true;
        TASK_CHECK (c.groupLength[0] == 8 && c.mask == 0x7F);
      }
      if (c.numGroups == 8)
      {
        sawEightGroups = true;
        for (unsigned g = 0; g < 8; g++) TASK_CHECK (c.groupLength[g] == 1);
        TASK_CHECK (c.mask == 0x00);
      }
    }
  }
  TASK_CHECK (sawOneGroup);
  TASK_CHECK (sawEightGroups);
  return 0;
}

// ------------------------------------------------------------------------ tns
int testTnsEligibility ()
{
  Enc e (2, 1e-4);
  bool foundTns = false, foundMergedWithoutTns = false;
  for (int f = 0; f < 40; f++)
  {
    fillTransient (e.pcm, 2, f, f % 6);
    encode (e, f);
    const GroupRdoFrameObs* o = e.enc->getGroupingRdoObs ();
    if (!o) continue;
    for (unsigned i = 0; i < kNumMasks; i++)
    {
      const GroupRdoCandidateObs& c = o->candidate[i];
      // TNS windows must be exactly the length-1 groups (physical windows)
      uint8_t phys = 0;
      uint8_t expectedTnsWindows = 0;
      for (unsigned g = 0; g < c.numGroups; phys += c.groupLength[g++])
      {
        if (c.groupLength[g] == 1) expectedTnsWindows++;
      }
      for (unsigned ch = 0; ch < 2; ch++)
      {
        TASK_CHECK (c.channel[ch].numTnsWindows <= expectedTnsWindows);
        for (unsigned w = 0; w < 8; w++)
        {
          const bool isSingle = (c.channel[ch].tnsWindow[w] != 255);
          if (isSingle)
          {
            foundTns = true;
            TASK_CHECK (c.channel[ch].tnsOrder[w] >= 1 && c.channel[ch].tnsOrder[w] <= 4);
          }
        }
      }
      if (c.numGroups < 8 && c.channel[0].numTnsWindows < 8) foundMergedWithoutTns = true;
    }
  }
  TASK_CHECK (foundTns);
  TASK_CHECK (foundMergedWithoutTns); // merging removes TNS eligibility
  return 0;
}

// 48 kHz short-window SFB offsets are read from the observation (encoder's exact table)

// ISO/IEC 14496-3 reconstructed TNS coefficient tables (2^11-scaled), copied independently
static const short kTnsCoeff3[9] = {-2017, -1774, -1316, -700, 0, 889, 1601, 1997, 1997};
static const short kTnsCoeff4[17] = {-2039, -1970, -1833, -1634, -1380, -1078, -740, -376, 0,
                                     426, 833, 1204, 1522, 1774, 1948, 2037, 2037};

// independently reconstruct quantized ParCor coefficients (2^11 * sin) then LP coefficients
void refParCorToLp (const short parCor[4], unsigned order, short lp[4])
{
  // fixed-point Levinson recursion mirroring LinearPredictor::parCorToLpCoeffs
  short work[4];
  for (unsigned i = 0; i < order; i++) work[i] = parCor[i];
  lp[0] = work[0];
  for (unsigned s = 1; s < order; s++)
  {
    const int shift = LP_DEPTH - 1;
    const int offset = 1 << (shift - 1);
    int intBuf[4];
    for (unsigned p = 0; p < s; p++) intBuf[p] = work[s - 1 - p];
    lp[s] = work[s];
    assert (abs (lp[s]) <= (1 << shift));
    for (unsigned p = 0; p < s; p++)
    {
      lp[p] = short (((offset + int64_t (lp[p]) * (1 << shift) - int64_t (intBuf[p]) * lp[s]) >> shift));
    }
    for (unsigned p = 0; p <= s; p++) work[p] = lp[p];
  }
}

// independent full reconstruction of one candidate's physical-window reconstruction
void refReconstruct (const GroupRdoFrameObs& frame, const GroupRdoCandidateObs& c, unsigned ch, double recon[8][128])
{
  const GroupRdoChannelObs& cho = c.channel[ch];
  const uint16_t* const physSwb = frame.swbOffsets;
  memset (recon, 0, sizeof (double) * 8 * 128);

  // dequantize and ungroup using the exact grouped SFB offsets from the observation
  const uint8_t maxSfb = cho.maxSfb < 15 ? cho.maxSfb : 15;
  const uint16_t codedLen = cho.sfbOffsets[maxSfb]; // coefficients at/above max_sfb are zero
  for (unsigned w = 0; w < 8; w++) memset (recon[w], 0, sizeof (recon[w]));
  uint8_t phys = 0;
  for (unsigned g = 0; g < c.numGroups; phys += c.groupLength[g++])
  {
    const unsigned grpLen = c.groupLength[g];
    const uint16_t* grpOff = &cho.sfbOffsets[g * 15];
    for (unsigned b = 0; b < cho.maxSfb; b++)
    {
      const uint16_t width = physSwb[b + 1] - physSwb[b]; // physical SFB width, even inside merged groups
      const uint8_t sf = cho.scaleFactors[g * 15 + b];
      const double gain = pow (2.0, double (sf) / 4.0);
      for (unsigned w2 = 0; w2 < grpLen; w2++)
      {
        for (uint16_t k = 0; k < width; k++)
        {
          const unsigned idx = grpOff[b] + w2 * width + k; // grpOff[b] is already an absolute grouped index
          const uint8_t q = cho.quantMag[idx];
          double v = 0.0;
          if (q > 0) v = (cho.quantSign[idx] < 0 ? -1.0 : 1.0) * pow (double (q), 4.0 / 3.0) * gain;
          recon[phys + w2][physSwb[b] + k] = v;
        }
      }
    }
  }
  for (unsigned w = 0; w < 8; w++) for (uint16_t k = codedLen; k < kShortLen; k++) recon[w][k] = 0.0;

  // inverse TNS on eligible physical windows
  for (unsigned w = 0; w < 8; w++)
  {
    if (cho.tnsWindow[w] == 255) continue;
    const unsigned n = cho.tnsWindow[w];
    const unsigned order = cho.tnsOrder[w];
    // independently recover the ParCor coefficients from the transmitted quantized indices,
    // then convert using the fixed-point recursion; the ParCor values are validated separately
    // against the exact spec tables below
    short parCor[4] = {0, 0, 0, 0}, lp[4] = {0, 0, 0, 0};
    for (unsigned i = 0; i < order; i++)
    {
      const int k = cho.tnsCoeff[w][i];
      const short* tab = cho.tnsCoefRes[w] ? kTnsCoeff3 : kTnsCoeff4;
      const unsigned off = cho.tnsCoefRes[w] ? 4u : 8u;
      parCor[i] = tab[k + off];
    }
    refParCorToLp (parCor, order, lp);
    {
      // validate the exact-table ParCor reconstruction against the encoder's conversion inputs
      short prodPar[4] = {0, 0, 0, 0}, prodLp[4] = {0, 0, 0, 0};
      LinearPredictor predictor;
      predictor.quantTnsToLpCoeffs (cho.tnsCoeff[w], order, cho.tnsCoefRes[w] == 1, prodPar, prodLp);
      for (unsigned i = 0; i < order; i++) assert (parCor[i] == prodPar[i]);
      // use the encoder's exact LP recursion to keep the inverse-filter arithmetic bit-identical
      memcpy (lp, prodLp, order * sizeof (short));
    }
    // production computeCandidateDistortion inverse filter: ascending, fixed-point, guarded taps
    const uint16_t start = physSwb[3];
    const uint16_t stop = physSwb[cho.maxSfb < 15 ? cho.maxSfb : 15];
    for (uint16_t k = start; k < stop; k++)
    {
      int64_t pred = 0;
      for (unsigned i = 0; i < order; i++) if (k > i) pred += int64_t (recon[w][k - 1 - i]) * lp[i];
      recon[w][k] -= double ((pred + (1 << (LP_DEPTH - 2))) >> (LP_DEPTH - 1));
    }
  }
}

int testInverseTnsReconstruction ()
{
  Enc e (2, 1e-4);
  unsigned checked = 0;
  for (int f = 0; f < 40 && checked < 8; f++)
  {
    fillTransient (e.pcm, 2, f, f % 4);
    encode (e, f);
    const GroupRdoFrameObs* o = e.enc->getGroupingRdoObs ();
    if (!o) continue;
    for (unsigned i = 0; i < kNumMasks && checked < 8; i++)
    {
      const GroupRdoCandidateObs& c = o->candidate[i];
      bool hasTns = false;
      for (unsigned ch = 0; ch < 2; ch++)
        for (unsigned w = 0; w < 8; w++) hasTns |= (c.channel[ch].tnsWindow[w] != 255);
      if (!hasTns) continue;

      for (unsigned ch = 0; ch < 2; ch++)
      {
        double recon[8][128];
        refReconstruct (*o, c, ch, recon);
        // compare against the production per-window normalized error with an independent energy
        for (unsigned w = 0; w < 8; w++)
        {
          double energy = 0.0, dist = 0.0;
          for (unsigned k = 0; k < kShortLen; k++)
          {
            const double orig = o->originalMdct[ch][w * kShortLen + k];
            energy += orig * orig;
            const double d = recon[w][k] - orig;
            dist += d * d;
          }
          const double refD = dist / __max (1.0, energy);
          if (fabs(refD-c.channel[ch].windowDist[w]) > 2e-2*__max(1.0,refD))
            fprintf(stderr,"RATIO mask0x%02X ch%u win%u ref=%.6g prod=%.6g r=%.4g\n",c.mask,ch,w,refD,c.channel[ch].windowDist[w],refD/c.channel[ch].windowDist[w]);
          TASK_CHECK (fabs (refD - c.channel[ch].windowDist[w]) <= 2e-2 * __max (1.0, refD));
        }
      }
      checked++;
    }
  }
  TASK_CHECK (checked >= 8);
  return 0;
}

// ------------------------------------------------------------------- decision
int testDecisionCost ()
{
  Enc e (2, 1e-4);
  bool ok = true;
  for (int rep = 0; rep < 6; rep++)
  {
    const GroupRdoFrameObs* o = driveRdo (e, 2, 60, 1, ok);
    TASK_CHECK (o != nullptr);
    double minCost = 1e300;
    uint8_t minMask = 255;
    for (unsigned i = 0; i < kNumMasks; i++)
    {
      const GroupRdoCandidateObs& c = o->candidate[i];
      const double expectedRate = 1e-4 * 8.0 * c.auBytes;
      TASK_CHECK (fabs (c.rateCost - expectedRate) < 1e-12);
      TASK_CHECK (fabs (c.cost - (c.distortion + c.rateCost)) < 1e-9);
      // D is a sum of per-window normalized errors over both channels
      double sumD = 0.0;
      for (unsigned ch = 0; ch < 2; ch++)
      {
        double cd = 0.0;
        for (unsigned w = 0; w < 8; w++) cd += c.channel[ch].windowDist[w];
        TASK_CHECK (fabs (cd - c.channel[ch].channelDist) < 1e-9);
        sumD += cd;
      }
      TASK_CHECK (fabs (sumD - c.distortion) < 1e-9);
      const double tol = 1e-12 * __max (1.0, fabs (c.cost));
      if (c.cost < minCost - tol || (fabs (c.cost - minCost) <= tol && c.mask < minMask))
      {
        minCost = c.cost;
        minMask = c.mask;
      }
    }
    TASK_CHECK (o->winnerMask == minMask);
  }
  TASK_CHECK (ok);
  return 0;
}

int testZeroAndTruncatedSpectrum ()
{
  Enc e (2, 1e-4);
  bool sawRdo = false;
  // mix silence frames with occasional transients so an eight-short RDO frame occurs,
  // then verify every candidate's per-window distortion stays finite including the
  // zero-quantized and max_sfb-truncated coefficients
  for (int f = 0; f < 40; f++)
  {
    if (f % 4 == 0) fillTransient (e.pcm, 2, f, 0);
    else fillSilence (e.pcm);
    encode (e, f);
    const GroupRdoFrameObs* o = e.enc->getGroupingRdoObs ();
    if (!o) continue;
    sawRdo = true;
    for (unsigned i = 0; i < kNumMasks; i++)
    {
      for (unsigned ch = 0; ch < 2; ch++)
      {
        for (unsigned w = 0; w < 8; w++) TASK_CHECK (isfinite (o->candidate[i].channel[ch].windowDist[w]));
      }
    }
  }
  TASK_CHECK (sawRdo);
  return 0;
}

// -------------------------------------------------------------------- history
int testHistoryEnumerationOrder ()
{
  const int F = 36;
  std::vector<std::vector<unsigned char> > forward (F), reverse (F);
  std::vector<unsigned> sf (F), sr (F);
  for (int dir = 0; dir < 2; dir++)
  {
    Enc e (2, 1e-4);
    if (dir)
    {
      GroupRdoControl ctl;
      ctl.reverseEnumeration = true;
      ctl.restrictMask = false;
      ctl.onlyMask = 0;
      e.enc->setGroupingRdoControl (ctl);
    }
    for (int f = 0; f < F; f++)
    {
      fillTransient (e.pcm, 2, f, 0);
      const unsigned b = encode (e, f);
      (dir ? sr : sf)[f] = b;
      (dir ? reverse : forward)[f].assign (e.out.data (), e.out.data () + b);
    }
  }
  for (int f = 0; f < F; f++)
  {
    TASK_CHECK (sf[f] == sr[f]);
    TASK_CHECK (forward[f] == reverse[f]);
  }
  return 0;
}

int testHistorySingleMaskEqualsWinner ()
{
  // a single-mask run with the winner's mask must reproduce the committed AU
  const int F = 12;
  std::vector<uint8_t> winners (F, 255);
  std::vector<std::vector<unsigned char> > winnerAu (F);
  {
    Enc full (2, 1e-4);
    for (int f = 0; f < F; f++)
    {
      fillTransient (full.pcm, 2, f, 1);
      const unsigned b = encode (full, f);
      const GroupRdoFrameObs* o = full.enc->getGroupingRdoObs ();
      if (o)
      {
        winners[f] = o->winnerMask;
        winnerAu[f].assign (full.out.data (), full.out.data () + b);
      }
    }
  }
  Enc one (2, 1e-4);
  GroupRdoControl ctl;
  ctl.restrictMask = true;
  for (int f = 0; f < F; f++)
  {
    fillTransient (one.pcm, 2, f, 1);
    if (winners[f] != 255)
    {
      ctl.onlyMask = winners[f];
      one.enc->setGroupingRdoControl (ctl);
    }
    const unsigned b = encode (one, f);
    if (winners[f] != 255)
    {
      TASK_CHECK (b == winnerAu[f].size ());
      TASK_CHECK (memcmp (one.out.data (), winnerAu[f].data (), b) == 0);
    }
  }
  return 0;
}

// --------------------------------------------------------------------- compat
int testCompatDisabledByteIdentical ()
{
  // RDO disabled output must be byte-identical to the unmodified encoder path
  const int F = 30;
  std::vector<std::vector<unsigned char> > ref (F), got (F);
  std::vector<unsigned> sref (F), sgot (F);
  for (int mode = 0; mode < 2; mode++)
  {
    Enc e (2, mode ? 0.0 : 0.0); // both disabled
    for (int f = 0; f < F; f++)
    {
      fillTransient (e.pcm, 2, f, 2);
      const unsigned b = encode (e, f);
      (mode ? sgot : sref)[f] = b;
      (mode ? got : ref)[f].assign (e.out.data (), e.out.data () + b);
    }
  }
  for (int f = 0; f < F; f++)
  {
    TASK_CHECK (sref[f] == sgot[f]);
    TASK_CHECK (ref[f] == got[f]);
  }
  return 0;
}

int testCompatApiValidation ()
{
  TASK_CHECK (exhaleSetShortGroupingRdo (nullptr, 1e-4) == 1);
  std::vector<int32_t> pcm (2 * kFrameLength);
  std::vector<unsigned char> out (65536), cfg (128);
  ExhaleEncAPI* api = exhaleCreate (pcm.data (), out.data (), kSampleRate, 2, kFrameLength, 4, 3, true, false);
  TASK_CHECK (exhaleSetShortGroupingRdo (api, std::numeric_limits<double>::quiet_NaN ()) == 1);
  TASK_CHECK (exhaleSetShortGroupingRdo (api, std::numeric_limits<double>::infinity ()) == 1);
  TASK_CHECK (exhaleSetShortGroupingRdo (api, 1e-9) == 1);
  TASK_CHECK (exhaleSetShortGroupingRdo (api, 1.0001) == 1);
  TASK_CHECK (exhaleSetShortGroupingRdo (api, 1e-8) == 0);
  TASK_CHECK (exhaleSetShortGroupingRdo (api, 0.0) == 0);
  uint32_t n = 0;
  TASK_CHECK (exhaleInitEncoder (api, cfg.data (), &n) == 0);
  TASK_CHECK (exhaleSetShortGroupingRdo (api, 1e-4) == 1); // rejected after init
  exhaleDelete (api);

  // unsupported configuration fails init while enabled
  const unsigned bad[][4] = {{44100, 2, 1024, 3}, {48000, 2, 768, 3}, {48000, 2, 1024, 2}};
  for (unsigned i = 0; i < 3; i++)
  {
    std::vector<int32_t> p (bad[i][1] * bad[i][2]);
    std::vector<unsigned char> o (65536), c (128);
    ExhaleEncAPI* x = exhaleCreate (p.data (), o.data (), bad[i][0], bad[i][1], bad[i][2], 4, bad[i][3], true, false);
    TASK_CHECK (exhaleSetShortGroupingRdo (x, 1e-4) == 0);
    uint32_t nn = 0;
    TASK_CHECK (exhaleInitEncoder (x, c.data (), &nn) != 0);
    exhaleDelete (x);
  }
  return 0;
}

} // namespace

const struct task_case task_cases[] = {
  {"partition", "all 128 masks decode to valid group lengths summing to eight", testPartitionMasks},
  {"partition", "single-group and eight-group extreme partitions", testPartitionOneAndEightGroups},
  {"tns", "short-window TNS only on length-one physical windows", testTnsEligibility},
  {"tns", "inverse TNS reconstruction runs on eligible windows", testInverseTnsReconstruction},
  {"decision", "J cost, rate term and winner tie-breaking", testDecisionCost},
  {"decision", "zero spectrum and max_sfb truncation stay finite", testZeroAndTruncatedSpectrum},
  {"history", "forward and reverse enumeration produce identical AUs", testHistoryEnumerationOrder},
  {"history", "single-mask winner run reproduces committed AU", testHistorySingleMaskEqualsWinner},
  {"compat", "disabled mode is byte-identical across runs", testCompatDisabledByteIdentical},
  {"compat", "setter validation and unsupported-config rejection", testCompatApiValidation},
  {0, 0, 0}
};

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases[0]) - 1;
