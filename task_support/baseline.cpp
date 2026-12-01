#include "Ap4.h"
#include "Ap4Eac3Parser.h"
#include <vector>
#include <cstdio>
#include <cassert>
#include <cstring>
int main(){
 FILE*f=fopen("task_support/normal.ec3","rb");assert(f);std::vector<AP4_UI08> src;int c;while((c=fgetc(f))!=EOF)src.push_back((AP4_UI08)c);assert(!ferror(f));fclose(f);assert(src.size()==2304);
 AP4_Eac3Parser parser;AP4_Size n=(AP4_Size)src.size();assert(parser.Feed(src.data(),&n)==AP4_SUCCESS);assert(n==src.size());assert(parser.Feed(NULL,NULL,AP4_BITSTREAM_FLAG_EOS)==AP4_SUCCESS);unsigned count=0,total=0;
 while(parser.GetBytesAvailable()){AP4_Eac3Frame frame;assert(parser.FindFrame(frame)==AP4_SUCCESS);assert(frame.m_Info.m_FrameSize==768);assert(frame.m_Info.m_SampleRate==48000);assert(frame.m_Info.m_ChannelCount==2);assert(frame.m_Info.m_Eac3SubStream.num_dep_sub==0);std::vector<AP4_UI08> bytes(frame.m_Info.m_FrameSize);frame.m_Source->ReadBytes(bytes.data(),frame.m_Info.m_FrameSize);assert(!memcmp(bytes.data(),src.data()+total,bytes.size()));total+=bytes.size();count++;}assert(count==3&&total==src.size());
 AP4_ByteStream*bs=NULL;assert(AP4_FileByteStream::Create(".task-build/normal.mp4",AP4_FileByteStream::STREAM_MODE_READ,bs)==AP4_SUCCESS);{AP4_File file(*bs);AP4_Movie*movie=file.GetMovie();assert(movie);AP4_Track*t=movie->GetTrack(AP4_Track::TYPE_AUDIO);assert(t&&t->GetSampleCount()==3&&t->GetMediaTimeScale()==48000);total=0;for(unsigned i=0;i<3;i++){AP4_Sample sample;AP4_DataBuffer data;assert(t->ReadSample(i,sample,data)==AP4_SUCCESS);assert(sample.GetDuration()==1536);assert(data.GetDataSize()==768);assert(!memcmp(data.GetData(),src.data()+total,768));total+=768;}assert(total==src.size());}bs->Release();puts("BASELINE_EAC3_PASS syncframes=3 mp4_samples=3 duration=4608 rate=48000 bytes=2304");
}
