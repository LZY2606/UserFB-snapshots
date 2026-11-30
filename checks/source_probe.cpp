#include <cmath>
#include <cstdio>
#include <cassert>
#include "AudioFile.h"
int main() {
    AudioFile<double> src, dst;
    src.setAudioBufferSize(2,8);
    src.setBitDepth(16);
    src.setSampleRate(48000);
    src.samples[0][3]=0.25;
    src.samples[1][7]=-0.25;
    std::vector<uint8_t> bytes;
    assert(src.saveToMemory(bytes,AudioFileFormat::Aiff));
    assert(bytes.size()>60 && dst.loadFromMemory(bytes));
    assert(dst.getNumChannels()==2 && dst.getNumSamplesPerChannel()==8 && dst.getSampleRate()==48000);
    assert(std::abs(dst.samples[0][3]-.25)<.0001 && std::abs(dst.samples[1][7]+.25)<.0001);
    std::puts("baseline ok");
}
