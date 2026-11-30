// Example for the optional feedback silence protection
// (srt_set_feedback_gate). Exercises the public C API with valid and
// invalid configurations on plain sockets; no network peer is needed.

#include <cstdio>

#include "srtcore/srt.h"

int main()
{
    if (srt_startup() != 0)
        return 1;

    SRTSOCKET u = srt_create_socket();
    if (u == SRT_INVALID_SOCK)
        return 2;

    // Valid on a regular live/message socket, also before connecting.
    if (srt_set_feedback_gate(u, 200, 50) != 0)
        return 3;
    // Boundary values: shortest quiet, longest quiet, probe == quiet.
    if (srt_set_feedback_gate(u, 50, 1) != 0)
        return 4;
    if (srt_set_feedback_gate(u, 60000, 60000) != 0)
        return 5;
    // Reconfiguration and disabling are always accepted when valid.
    if (srt_set_feedback_gate(u, 100, 20) != 0)
        return 6;
    if (srt_set_feedback_gate(u, 0, 0) != 0)
        return 7;

    // Invalid combinations must be rejected and preserve the state.
    if (srt_set_feedback_gate(u, 49, 10) == 0)     // quiet below minimum
        return 8;
    if (srt_set_feedback_gate(u, 60001, 10) == 0)  // quiet above maximum
        return 9;
    if (srt_set_feedback_gate(u, 100, 0) == 0)     // probe missing
        return 10;
    if (srt_set_feedback_gate(u, 100, 101) == 0)   // probe exceeds quiet
        return 11;
    if (srt_set_feedback_gate(u, 0, 5) == 0)       // quiet missing
        return 12;
    if (srt_set_feedback_gate(u, -1, -1) == 0)     // negative values
        return 13;
    // The previous (valid) configuration survived the rejected calls:
    // disabling still works.
    if (srt_set_feedback_gate(u, 0, 0) != 0)
        return 14;

    // An invalid socket is rejected.
    if (srt_set_feedback_gate(SRT_INVALID_SOCK, 100, 10) == 0)
        return 15;

    // A file (stream) transfer socket is not eligible.
    SRTSOCKET f = srt_create_socket();
    if (f == SRT_INVALID_SOCK)
        return 16;
    SRT_TRANSTYPE filemode = SRTT_FILE;
    if (srt_setsockflag(f, SRTO_TRANSTYPE, &filemode, sizeof filemode) != 0)
        return 17;
    if (srt_set_feedback_gate(f, 100, 10) == 0)
        return 18;
    if (srt_close(f) != 0)
        return 19;

    // A socket with a packet filter configured is not eligible.
    SRTSOCKET p = srt_create_socket();
    if (p == SRT_INVALID_SOCK)
        return 20;
    const char filter[] = "fec,cols:10,rows:5";
    if (srt_setsockflag(p, SRTO_PACKETFILTER, filter, (int) sizeof filter - 1) != 0)
        return 21;
    if (srt_set_feedback_gate(p, 100, 10) == 0)
        return 22;
    if (srt_close(p) != 0)
        return 23;

    if (srt_close(u) != 0)
        return 24;

    std::printf("FEEDBACK_GATE_EXAMPLE ok\n");

    return srt_cleanup();
}
