#include "srtcore/buffer_snd.h"
#include <cstring>
#include <iostream>
int main() {
    srt::CSndBuffer buffer(AF_INET, 16, 4, 0);
    SRT_MSGCTRL ctl = srt_msgctrl_default;
    ctl.pktseq = 0x7ffffffe;
    const char input[] = "ABCDEFGH";
    buffer.addBuffer(input, 8, ctl);
    if (buffer.getCurrBufSize() != 2) return 2;
    srt::CPacket a,b,c;
    srt::sync::steady_clock::time_point when;
    int skipped = -1;
    if (buffer.readData(a,when,0,skipped)!=4 || skipped!=0 || std::memcmp(a.data(),input,4)) return 3;
    if (buffer.readData(b,when,0,skipped)!=4 || std::memcmp(b.data(),input+4,4)) return 4;
    if (buffer.readData(c,when,0,skipped)!=0) return 5;
    buffer.ackData(1);
    if (buffer.getCurrBufSize()!=1) return 6;
    buffer.ackData(1);
    if (buffer.getCurrBufSize()!=0) return 7;
    std::cout << "SRT_BASELINE payload=ABCDEFGH packets=2 ack_remaining=0" << std::endl;
}
