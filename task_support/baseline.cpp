#include "wels/codec_api.h"
#include <cstdio>
#include <cstring>
#include <vector>
#include <cstdint>
#define REQUIRE(x) do{if(!(x)){std::fprintf(stderr,"baseline line=%d failed: %s\n",__LINE__,#x);return 1;}}while(0)
int main(){
 ISVCEncoder *e=NULL;ISVCDecoder *d=NULL;SEncParamExt p;SDecodingParam dp;SSourcePicture pic;
 REQUIRE(WelsCreateSVCEncoder(&e)==0&&e);int level=WELS_LOG_ERROR;e->SetOption(ENCODER_OPTION_TRACE_LEVEL,&level);
 REQUIRE(e->GetDefaultParams(&p)==0);p.iUsageType=CAMERA_VIDEO_REAL_TIME;p.iPicWidth=p.iPicHeight=64;p.fMaxFrameRate=25;
 p.iRCMode=RC_BITRATE_MODE;p.iTargetBitrate=80000;p.iMaxBitrate=120000;p.iTemporalLayerNum=1;p.iSpatialLayerNum=1;
 p.iMultipleThreadIdc=1;p.bEnableFrameSkip=false;p.bEnableDenoise=false;p.bEnableBackgroundDetection=false;p.bEnableAdaptiveQuant=false;p.bEnableSceneChangeDetect=false;p.bEnableLongTermReference=false;p.iPaddingFlag=0;p.uiIntraPeriod=16;
 p.sSpatialLayers[0].iVideoWidth=p.sSpatialLayers[0].iVideoHeight=64;p.sSpatialLayers[0].fFrameRate=25;p.sSpatialLayers[0].iSpatialBitrate=80000;p.sSpatialLayers[0].iMaxSpatialBitrate=120000;p.sSpatialLayers[0].sSliceArgument.uiSliceMode=SM_SINGLE_SLICE;
 REQUIRE(e->InitializeExt(&p)==0);REQUIRE(WelsCreateDecoder(&d)==0&&d);d->SetOption(DECODER_OPTION_TRACE_LEVEL,&level);
 std::memset(&dp,0,sizeof(dp));dp.uiTargetDqLayer=255;dp.eEcActiveIdc=ERROR_CON_DISABLE;dp.sVideoProperty.eVideoBsType=VIDEO_BITSTREAM_AVC;REQUIRE(d->Initialize(&dp)==0);
 std::vector<unsigned char> pixels(64*64*3/2),au;std::memset(&pic,0,sizeof(pic));pic.iColorFormat=videoFormatI420;pic.iPicWidth=pic.iPicHeight=64;pic.iStride[0]=64;pic.iStride[1]=pic.iStride[2]=32;pic.pData[0]=pixels.data();pic.pData[1]=pixels.data()+4096;pic.pData[2]=pixels.data()+5120;
 int frames=0;size_t bytes=0;uint64_t checksum=0;
 for(int f=0;f<24;f++){
  for(int j=0;j<4096;j++)pixels[j]=static_cast<unsigned char>((j*3+(j/64)*11+f*7)^((j+f*13)>>2));std::memset(pixels.data()+4096,128,2048);pic.uiTimeStamp=static_cast<long long>(f)*40;
  SFrameBSInfo out;std::memset(&out,0,sizeof(out));REQUIRE(e->EncodeFrame(&pic,&out)==0);REQUIRE(out.eFrameType!=videoFrameTypeSkip);au.clear();
  for(int l=0;l<out.iLayerNum;l++){SLayerBSInfo &s=out.sLayerInfo[l];int n=0;for(int j=0;j<s.iNalCount;j++)n+=s.pNalLengthInByte[j];REQUIRE(n>=0);au.insert(au.end(),s.pBsBuf,s.pBsBuf+n);}
  REQUIRE(!au.empty()&&static_cast<int>(au.size())==out.iFrameSizeInBytes);bytes+=au.size();unsigned char *decoded[3]={NULL,NULL,NULL};SBufferInfo bi;std::memset(&bi,0,sizeof(bi));REQUIRE(d->DecodeFrameNoDelay(au.data(),static_cast<int>(au.size()),decoded,&bi)==dsErrorFree);REQUIRE(bi.iBufferStatus==1&&decoded[0]);REQUIRE(bi.UsrData.sSystemBuffer.iWidth==64&&bi.UsrData.sSystemBuffer.iHeight==64);
  for(int j=0;j<64;j++)checksum=checksum*33+decoded[0][j*bi.UsrData.sSystemBuffer.iStride[0]+f%64];frames++;
 }
 REQUIRE(frames==24&&bytes>0&&checksum!=0);std::printf("OPENH264_BASELINE frames=%d bytes=%zu checksum=%llu\n",frames,bytes,static_cast<unsigned long long>(checksum));d->Uninitialize();WelsDestroyDecoder(d);e->Uninitialize();WelsDestroySVCEncoder(e);return 0;
}
