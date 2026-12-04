#include "distrho/src/DistrhoPlugin.cpp"
#include <cassert>
#include <cstdio>
int main(){using namespace DISTRHO;d_nextBufferSize=64;d_nextSampleRate=48000;PluginExporter p(nullptr,nullptr,nullptr,nullptr);p.setParameterValue(0,0);float in[64],out[64];for(int i=0;i<64;i++)in[i]=float(i-32)/64;const float*ins[]={in};float*outs[]={out};p.run(ins,outs,64);for(int i=0;i<64;i++)assert(in[i]==out[i]);printf("DPF_BASELINE_OK frames=64 latency=0\n");}
