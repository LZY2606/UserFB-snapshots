/*!
 * \file rc_windows_trace.cpp
 *
 * Small standalone driver that encodes a deterministic I420 sequence through
 * the public EncodeFrame API and records, per input frame, the timestamp,
 * skip state and the really-charged byte length of every spatial layer.
 *
 * This target links only against the production codec library, so every
 * helper here is local; nothing from the test oracle implementation is used.
 *
 * Usage: rc_windows_trace <output csv path>
 * Returns non-zero on any failure.
 */
#include <cstdio>
#include <cstring>
#include <vector>

#include "codec_api.h"
#include "codec_app_def.h"

namespace {

const int kWidthBase = 32;
const int kHeightBase = 32;
const int kWidthEnh = 64;
const int kHeightEnh = 64;
const float kFrameRate = 10.0f;
const int kFrames = 24;  // 2.4s of input, always above the 16-frame minimum

struct RawPicture {
  std::vector<unsigned char> plane;
  SSourcePicture pic;
  RawPicture (int width, int height) : plane (width * height * 3 / 2) {
    std::memset (&pic, 0, sizeof (pic));
    pic.iColorFormat = videoFormatI420;
    pic.iPicWidth = width;
    pic.iPicHeight = height;
    pic.iStride[0] = width;
    pic.iStride[1] = pic.iStride[2] = width / 2;
    pic.pData[0] = plane.data();
    pic.pData[1] = plane.data() + width * height;
    pic.pData[2] = pic.pData[1] + width * height / 4;
  }
};

// Deterministic moving texture with a static band and a mid-sequence
// complexity jump, matching the frames used by the regression cases.
void FillFrame (std::vector<unsigned char>& plane, int width, int height,
                int frame_index, int jump_frame) {
  const int y_size = width * height;
  const int chroma = y_size / 4;
  const bool jumped = frame_index >= jump_frame;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      int v = (x * 5 + y * 11 + frame_index * 7) & 0xff;
      v ^= ((x + frame_index) * (y + 3)) & 0x3f;
      if (jumped)
        v = (v * 3 + ((x ^ y) & 0x1f) * 7) & 0xff;
      if (y >= height / 2)
        v = (v + 40) & 0xff;
      plane[y * width + x] = static_cast<unsigned char> (v);
    }
  }
  for (int i = 0; i < chroma * 2; ++i) {
    int v = 128 + (((i * 13 + frame_index * 5) ^ (jumped ? 0x5a : 0x11)) & 0x1f) - 16;
    plane[y_size + i] = static_cast<unsigned char> (v & 0xff);
  }
}

void FillLayer (SSpatialLayerConfig& l, int w, int h, float fps, int br,
                int max_br) {
  l.iVideoWidth = w;
  l.iVideoHeight = h;
  l.fFrameRate = fps;
  l.iSpatialBitrate = br;
  l.iMaxSpatialBitrate = max_br;
  l.sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
  l.sSliceArgument.uiSliceNum = 1;
}

void BuildParam (SEncParamExt& p) {
  std::memset (&p, 0, sizeof (p));
  p.iUsageType = CAMERA_VIDEO_REAL_TIME;
  p.iRCMode = RC_BITRATE_MODE;
  p.bFixRCOverShoot = true;
  p.iMultipleThreadIdc = 1;
  p.iTemporalLayerNum = 2;
  p.iSpatialLayerNum = 2;
  p.bSimulcastAVC = false;
  p.bEnableFrameSkip = true;
  p.iPaddingFlag = 0;
  p.bEnableLongTermReference = false;
  p.bEnableDenoise = false;
  p.bEnableBackgroundDetection = false;
  p.bEnableAdaptiveQuant = false;
  p.bEnableSceneChangeDetect = false;
  p.bEnableSSEI = false;
  p.uiIntraPeriod = 32;
  p.iPicWidth = kWidthEnh;
  p.iPicHeight = kHeightEnh;
  p.fMaxFrameRate = kFrameRate;
  p.iTargetBitrate = 48000 + 96000;
  p.iMaxBitrate = 72000 + 144000;
  FillLayer (p.sSpatialLayers[0], kWidthBase, kHeightBase, kFrameRate,
             48000, 72000);
  FillLayer (p.sSpatialLayers[1], kWidthEnh, kHeightEnh, kFrameRate,
             96000, 144000);
}

int StartCode (const unsigned char* p) {
  if (p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1)
    return 4;
  if (p[0] == 0 && p[1] == 0 && p[2] == 1)
    return 3;
  return 0;
}

}  // namespace

int main (int argc, char** argv) {
  if (argc != 2) {
    std::fprintf (stderr, "usage: %s <trace csv path>\n",
                  argc > 0 ? argv[0] : "rc_windows_trace");
    return 2;
  }
  std::FILE* out = std::fopen (argv[1], "wb");
  if (!out) {
    std::fprintf (stderr, "cannot open %s\n", argv[1]);
    return 2;
  }

  ISVCEncoder* encoder = NULL;
  if (WelsCreateSVCEncoder (&encoder) != 0 || !encoder) {
    std::fclose (out);
    return 3;
  }
  int level = WELS_LOG_ERROR;
  encoder->SetOption (ENCODER_OPTION_TRACE_LEVEL, &level);

  SEncParamExt param;
  BuildParam (param);
  if (encoder->InitializeExt (&param) != cmResultSuccess) {
    std::fclose (out);
    WelsDestroySVCEncoder (encoder);
    return 4;
  }

  RawPicture storage (kWidthEnh, kHeightEnh);
  std::fprintf (out,
                "timestamp_ms,frame_type,skipped,au_bytes,layer_count,"
                "did,layer_type,temporal_id,layer_bytes,nal_count,"
                "parameter_set_nals,prefix_nals,slice_nals\n");

  int encoded = 0;
  int skipped = 0;
  for (int f = 0; f < kFrames; ++f) {
    FillFrame (storage.plane, kWidthEnh, kHeightEnh, f, kFrames / 2);
    const long long ts = static_cast<long long> (f) * 100;
    storage.pic.uiTimeStamp = ts;

    SFrameBSInfo info;
    std::memset (&info, 0, sizeof (info));
    if (encoder->EncodeFrame (&storage.pic, &info) != cmResultSuccess) {
      std::fclose (out);
      WelsDestroySVCEncoder (encoder);
      return 5;
    }
    const bool is_skip = (info.eFrameType == videoFrameTypeSkip);
    if (is_skip)
      ++skipped;
    else
      ++encoded;

    int parameter_set_nals = 0;
    int prefix_nals = 0;
    int slice_nals = 0;
    for (int li = 0; li < info.iLayerNum; ++li) {
      const SLayerBSInfo& sl = info.sLayerInfo[li];
      int layer_bytes = 0;
      const unsigned char* ptr = sl.pBsBuf;
      for (int n = 0; n < sl.iNalCount; ++n) {
        const int nal_len = sl.pNalLengthInByte[n];
        const int sc = StartCode (ptr);
        const int nal_type = ptr[sc] & 0x1f;
        if (nal_type == 7 || nal_type == 8 || nal_type == 15)
          ++parameter_set_nals;
        else if (nal_type == 14)
          ++prefix_nals;
        else if (nal_type == 1 || nal_type == 5 || nal_type == 20)
          ++slice_nals;
        layer_bytes += nal_len;
        ptr += nal_len;
      }
      std::fprintf (out,
                    "%lld,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
                    ts, info.eFrameType, is_skip ? 1 : 0,
                    info.iFrameSizeInBytes, info.iLayerNum,
                    static_cast<int> (sl.uiSpatialId),
                    static_cast<int> (sl.uiLayerType),
                    static_cast<int> (sl.uiTemporalId), layer_bytes,
                    sl.iNalCount, parameter_set_nals, prefix_nals,
                    slice_nals);
    }
    if (info.iLayerNum == 0) {
      std::fprintf (out, "%lld,%d,%d,%d,0\n", ts, info.eFrameType,
                    is_skip ? 1 : 0, info.iFrameSizeInBytes);
    }
  }

  std::fclose (out);
  encoder->Uninitialize();
  WelsDestroySVCEncoder (encoder);

  if (encoded + skipped != kFrames || encoded < 16) {
    std::fprintf (stderr,
                  "trace failed: encoded=%d skipped=%d total=%d\n",
                  encoded, skipped, kFrames);
    return 6;
  }
  std::printf ("RC_WINDOWS_TRACE frames=%d encoded=%d skipped=%d file=%s\n",
               kFrames, encoded, skipped, argv[1]);
  return 0;
}
