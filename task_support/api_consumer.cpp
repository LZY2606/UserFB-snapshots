#include "srtcore/srt.h"
int main() {
    if(srt_startup()!=0) return 1;
    SRTSOCKET u=srt_create_socket();
    if(u==SRT_INVALID_SOCK) return 2;
    if(srt_set_feedback_gate(u,100,20)!=0) return 3;
    if(srt_set_feedback_gate(u,0,0)!=0) return 4;
    if(srt_close(u)!=0) return 5;
    return srt_cleanup();
}
