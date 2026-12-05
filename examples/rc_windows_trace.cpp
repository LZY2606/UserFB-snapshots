// Encodes a deterministic moving-texture sequence through the real encoder
// and writes a per-frame trace of the rate controller's view: layer charge,
// skip decision, and timestamp.  Intended as a small standalone instrument
// for the max-bitrate window work.
//
// Usage: rc_windows_trace <output.csv>
// Exit status is non-zero on any encoding failure, short output, or missing
// file argument.

#define private public
#include "welsEncoderExt.h"
#undef private

#include "codec_api.h"

#include <stdio.h>
#include <string.h>
#include <vector>
#include <cmath>

using namespace WelsEnc;

namespace {

const int kWidth = 320;
const int kHeight = 192;
const int kFrameCount = 200; // >= 16 input pictures
const int kFps = 25;

void MakeFrame(int frame, std::vector<unsigned char>* pixels) {
  pixels->resize(kWidth * kHeight * 3 / 2);
  // Alternating static plateau / moving texture / complexity jump.
  const bool staticPart = (frame < 40) || (frame >= 90 && frame < 130);
  for (int j = 0; j < kHeight; ++j) {
    for (int i = 0; i < kWidth; ++i) {
      double value;
      if (staticPart) {
        value = 112 + ((i + j) % 64) * 0.7;
      } else if (frame >= 150 && frame < 170) {
        value = 90 + 100 * std::sin((i * 2 + frame * 9) * 0.11) +
                45 * std::cos((j * 3 + frame * 4) * 0.09);
      } else {
        value = 127 + 62 * std::sin((i + frame * 3) * 0.09) +
                36 * std::cos((j + frame * 2) * 0.11);
      }
      int v = static_cast<int>(value);
      (*pixels)[j * kWidth + i] = static_cast<unsigned char>(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
  }
  for (int i = 0; i < kWidth * kHeight / 4; ++i) {
    (*pixels)[kWidth * kHeight + i] = 128;
    (*pixels)[kWidth * kHeight + kWidth * kHeight / 4 + i] = 128;
  }
}

bool HasStartCode(const unsigned char* data, int size, int pos) {
  if (pos + 3 <= size && data[pos] == 0 && data[pos + 1] == 0 && data[pos + 2] == 1) return true;
  if (pos + 4 <= size && data[pos] == 0 && data[pos + 1] == 0 && data[pos + 2] == 0 &&
      data[pos + 3] == 1) {
    return true;
  }
  return false;
}

// Collects the Annex-B NALs of one video-coding layer and reports how many
// are parameter sets, AVC slices, extension slices, and prefixes.
void ClassifyLayer(const SLayerBSInfo& layer, int* params, int* prefix, int* avc, int* ext) {
  *params = *prefix = *avc = *ext = 0;
  int total = 0;
  for (int i = 0; i < layer.iNalCount; ++i) total += layer.pNalLengthInByte[i];
  int pos = 0;
  while (pos < total) {
    if (!HasStartCode(layer.pBsBuf, total, pos)) {
      ++pos;
      continue;
    }
    int codeLength = 3;
    if (pos + 4 <= total && layer.pBsBuf[pos + 3] == 1) codeLength = 4;
    const int header = pos + codeLength;
    if (header >= total) break;
    const int type = layer.pBsBuf[header] & 0x1f;
    if (type == 7 || type == 8 || type == 15) ++*params;
    else if (type == 14) ++*prefix;
    else if (type == 1 || type == 5) ++*avc;
    else if (type == 20) ++*ext;
    pos = header + 1;
  }
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2 || argv[1] == NULL || argv[1][0] == '\0') {
    fprintf(stderr, "usage: %s <output.csv>\n", argv[0]);
    return 2;
  }

  ISVCEncoder* encoder = NULL;
  if (WelsCreateSVCEncoder(&encoder) != 0 || encoder == NULL) {
    return 1;
  }
  SEncParamExt param;
  encoder->GetDefaultParams(&param);
  param.iUsageType = CAMERA_VIDEO_REAL_TIME;
  param.iPicWidth = kWidth;
  param.iPicHeight = kHeight;
  param.fMaxFrameRate = kFps;
  param.iRCMode = RC_BITRATE_MODE;
  param.iTargetBitrate = 120000;
  param.iMaxBitrate = 160000;
  param.iTemporalLayerNum = 2;
  param.iSpatialLayerNum = 2;
  param.iMultipleThreadIdc = 1;
  param.bEnableFrameSkip = true;
  param.bEnableDenoise = false;
  param.bEnableBackgroundDetection = false;
  param.bEnableAdaptiveQuant = false;
  param.bEnableSceneChangeDetect = false;
  param.bEnableLongTermReference = false;
  param.iPaddingFlag = 0;
  param.uiIntraPeriod = 0;
  param.bFixRCOverShoot = true;
  param.iEntropyCodingModeFlag = 0;
  for (int i = 0; i < 2; ++i) {
    param.sSpatialLayers[i].iVideoWidth = i ? kWidth : kWidth / 2;
    param.sSpatialLayers[i].iVideoHeight = i ? kHeight : kHeight / 2;
    param.sSpatialLayers[i].fFrameRate = kFps;
    param.sSpatialLayers[i].iSpatialBitrate = i ? 80000 : 40000;
    param.sSpatialLayers[i].iMaxSpatialBitrate = i ? 96000 : 48000;
    param.sSpatialLayers[i].sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
  }
  int traceLevel = WELS_LOG_ERROR;
  encoder->SetOption(ENCODER_OPTION_TRACE_LEVEL, &traceLevel);
  if (encoder->InitializeExt(&param) != 0) {
    WelsDestroySVCEncoder(encoder);
    return 1;
  }
  sWelsEncCtx* ctx = static_cast<CWelsH264SVCEncoder*>(encoder)->m_pEncContext;

  FILE* out = fopen(argv[1], "wb");
  if (out == NULL) {
    encoder->Uninitialize();
    WelsDestroySVCEncoder(encoder);
    return 3;
  }
  fprintf(out, "frame,tsms,skip,window_interval,window_shift,"
               "layer,did,tid,layertype,nal_params,nal_prefix,nal_avc,nal_ext,bytes,"
               "charged_bits,avg_qp,buffer_skip,buffer_max_even,buffer_max_odd,"
               "remaining_bits,skip_frames,continual_skips\n");

  int coded = 0;
  int skipped = 0;
  bool ok = true;
  for (int frame = 0; frame < kFrameCount && ok; ++frame) {
    std::vector<unsigned char> pixels;
    MakeFrame(frame, &pixels);
    SSourcePicture picture;
    memset(&picture, 0, sizeof(picture));
    picture.iColorFormat = videoFormatI420;
    picture.iPicWidth = kWidth;
    picture.iPicHeight = kHeight;
    picture.iStride[0] = kWidth;
    picture.iStride[1] = picture.iStride[2] = kWidth / 2;
    picture.pData[0] = pixels.data();
    picture.pData[1] = pixels.data() + kWidth * kHeight;
    picture.pData[2] = pixels.data() + kWidth * kHeight + kWidth * kHeight / 4;
    picture.uiTimeStamp = static_cast<long long>(frame) * (1000 / kFps);

    SFrameBSInfo info;
    memset(&info, 0, sizeof(info));
    if (encoder->EncodeFrame(&picture, &info) != 0) {
      ok = false;
      break;
    }
    const bool skippedFrame = (info.eFrameType == videoFrameTypeSkip);
    if (skippedFrame) ++skipped; else ++coded;

    if (skippedFrame) {
      // One row for each dependency layer that was skipped.  No coded bits and
      // no temporal/slice identity are charged for a skipped layer.
      for (int d = 0; d < 2; ++d) {
        const SWelsSvcRc& rc = ctx->pWelsSvcRc[d];
        fprintf(out,
                "%d,%lld,1,%d,%d,%d,%d,-1,-1,0,0,0,0,0,%d,%d,%lld,%lld,%lld,%d,%d,%d\n",
                frame, static_cast<long long>(info.uiTimeStamp), ctx->iCheckWindowInterval,
                ctx->iCheckWindowIntervalShift, d, d, rc.iFrameDqBits, rc.iAverageFrameQp,
                static_cast<long long>(rc.iBufferFullnessSkip),
                static_cast<long long>(rc.iBufferMaxBRFullness[0]),
                static_cast<long long>(rc.iBufferMaxBRFullness[1]), rc.iRemainingBits,
                rc.iSkipFrameNum, rc.iContinualSkipFrames);
      }
      continue;
    }

    for (int l = 0; l < info.iLayerNum; ++l) {
      const SLayerBSInfo& layer = info.sLayerInfo[l];
      int bytes = 0;
      for (int i = 0; i < layer.iNalCount; ++i) bytes += layer.pNalLengthInByte[i];
      int params = 0, prefix = 0, avc = 0, ext = 0;
      ClassifyLayer(layer, &params, &prefix, &avc, &ext);
      const int did = static_cast<int>(layer.uiSpatialId);
      const SWelsSvcRc& rc = ctx->pWelsSvcRc[did];
      fprintf(out,
              "%d,%lld,0,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%lld,%lld,%lld,%d,%d,%d\n",
              frame, static_cast<long long>(info.uiTimeStamp), ctx->iCheckWindowInterval,
              ctx->iCheckWindowIntervalShift, l, did, static_cast<int>(layer.uiTemporalId),
              static_cast<int>(layer.uiLayerType), params, prefix, avc, ext, bytes,
              rc.iFrameDqBits, rc.iAverageFrameQp,
              static_cast<long long>(rc.iBufferFullnessSkip),
              static_cast<long long>(rc.iBufferMaxBRFullness[0]),
              static_cast<long long>(rc.iBufferMaxBRFullness[1]), rc.iRemainingBits,
              rc.iSkipFrameNum, rc.iContinualSkipFrames);
    }
  }

  fclose(out);
  encoder->Uninitialize();
  WelsDestroySVCEncoder(encoder);

  if (!ok) {
    fprintf(stderr, "encode failed after %d frames\n", coded + skipped);
    return 1;
  }
  if (coded < 16) {
    fprintf(stderr, "encoded too few pictures: %d\n", coded);
    return 1;
  }
  printf("RC_TRACE frames=%d coded=%d skipped=%d\n", coded + skipped, coded, skipped);
  return 0;
}
