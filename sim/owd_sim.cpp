// Single-bottleneck closed-loop simulator for ScreamV2Tx + ScreamRx.
// Sender and receiver use independent NTP Q16 clocks:
//   rx_clock = tx_clock * (1 + drift_ppm*1e-6) + rx_off
// Usage: owd_sim [key=value ...]
//   dur=30 rate=6 rtt=40 rx_off=0 drift=0 loss=0 reorder=0 seed=1
//   start=0 maxbr=8 cap2=0 trace=0 fbcount=1 (0 = do not bracket feedback calls)
#include "../code/RtpQueue.h"
#include "../code/ScreamRx.h"
#include "../code/ScreamTx.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

void packet_free(void* buf, uint32_t ssrc) {}

static uint64_t rng_state = 1;
static double urand() {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return double((rng_state >> 11) & ((1ULL << 53) - 1)) / double(1ULL << 53);
}

static uint64_t instructions_now() {
#if defined(__APPLE__)
    rusage_info_v4 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t*)&ri) == 0)
        return ri.ri_instructions;
#endif
    return 0;
}

struct Pkt {
    double tSend;    // sender time [s] when handed to the network
    double tArrive;  // sender time [s] when it reaches the receiver
    int size;
    uint16_t seqNr;
    uint32_t timeStamp;
    bool isMark;
    double qDelay;   // true bottleneck queueing delay [s]
};

int main(int argc, char** argv) {
    double dur = 30, rateMbps = 6, rttMs = 40, rxOff = 0, driftPpm = 0, loss = 0, reorder = 0;
    double startS = 0, maxBr = 8, cap2 = 0;
    int traceOut = 0;
    int fbCount = 1;
    long seedArg = 1;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        const char* eq = strchr(a, '=');
        if (!eq) { fprintf(stderr, "bad arg %s\n", a); return 2; }
        std::string k(a, eq - a);
        double v = atof(eq + 1);
        if (k == "dur") dur = v;
        else if (k == "rate") rateMbps = v;
        else if (k == "rtt") rttMs = v;
        else if (k == "rx_off") rxOff = v;
        else if (k == "drift") driftPpm = v;
        else if (k == "loss") loss = v;
        else if (k == "reorder") reorder = v;
        else if (k == "seed") seedArg = (long)v;
        else if (k == "start") startS = v;
        else if (k == "maxbr") maxBr = v;
        else if (k == "cap2") cap2 = v;
        else if (k == "trace") traceOut = (int)v;
        else if (k == "fbcount") fbCount = (int)v;
        else { fprintf(stderr, "unknown key %s\n", k.c_str()); return 2; }
    }
    rng_state = 0x9E3779B97F4A7C15ULL ^ (uint64_t)seedArg;

    const uint32_t ssrc = 10;
    const double fps = 50.0;
    const int mtu = 1200;
    ScreamV2Tx* tx = new ScreamV2Tx(0.7f, 0.8f, 0.06f, 10000, 1.5f, 1.5f, 2.0f, 0.05f, false, 3.0f, false, false);
    tx->setCwndMin(3000);
    tx->enablePacketPacing(true);
    RtpQueue* q = new RtpQueue();
    tx->registerNewStream(q, ssrc, 1.0f, 0.2e6f, 1.0e6f, float(maxBr * 1e6), 1.0f, false, 0.0f, false);
    ScreamRx* rx = new ScreamRx(0, -1);

    const uint32_t tick = 16;                      // Q16 units per step (~0.24 ms)
    const uint64_t nSteps = (uint64_t)(dur * 65536.0 / tick);
    const uint32_t txStart = (uint32_t)(int64_t)llround(startS * 65536.0);
    const int64_t rxOffQ16 = (int64_t)llround(rxOff * 65536.0);

    std::deque<Pkt> link;          // packets in flight on the path, ordered by arrival
    std::vector<Pkt> late;         // reordered packets (extra delay)
    double linkFree = 0.0;         // time the bottleneck becomes idle
    uint16_t seq = 1;
    uint32_t rtpTs = 0;
    double nextFrame = 0.0;
    double nextCall = -1.0;
    double nextSample = 2.0;
    unsigned char buf[2000];

    long nRx = 0, nLost = 0, nSent = 0;
    double sumEst = 0, sumTrue = 0, sumBr = 0, sumAbsErr = 0;
    long nSamples = 0;
    std::vector<double> trueSamples;
    double lastTrueQ = 0.0;
    uint64_t traceHash = 1469598103934665603ULL;

    uint64_t fbIns = 0, nFb = 0;
    uint64_t ins0 = instructions_now();
    uint64_t nextN = 0;
    for (uint64_t n = 0; n <= nSteps; n = nextN) {
        double t = double(n * tick) / 65536.0;
        uint32_t tNtp = txStart + (uint32_t)(n * tick);
        double rxClock = t * (1.0 + driftPpm * 1e-6);
        uint32_t tNtpRx = (uint32_t)(int64_t)(llround(rxClock * 65536.0) + rxOffQ16 + (int64_t)txStart);
        double rateBps = rateMbps * 1e6;
        if (cap2 > 0 && t >= dur * 0.5) rateBps = cap2 * 1e6;

        bool newData = false;
        if (t >= nextFrame) {
            float br = tx->getTargetBitrate(tNtp, ssrc);
            double jitter = 0.7 + 0.6 * urand();
            int bytes = (int)(br / 8.0 / fps * jitter);
            if (bytes < 100) bytes = 100;
            rtpTs += 90000 / (int)fps;
            int left = bytes;
            while (left > 0) {
                int sz = left > mtu ? mtu : left;
                left -= sz;
                q->push(0, sz, ssrc, seq++, left == 0, float(tNtp / 65536.0), rtpTs);
            }
            tx->newMediaFrame(tNtp, ssrc, bytes, true);
            nextFrame += 1.0 / fps;
            newData = true;
        }

        // Deliver packets that reached the receiver
        while (!link.empty() && link.front().tArrive <= t) {
            Pkt p = link.front();
            link.pop_front();
            rx->receive(tNtpRx, 0, ssrc, p.size, p.seqNr, 0x00, p.isMark, p.timeStamp);
            nRx++;
            lastTrueQ = p.qDelay;
        }
        for (size_t i = 0; i < late.size();) {
            if (late[i].tArrive <= t) {
                rx->receive(tNtpRx, 0, ssrc, late[i].size, late[i].seqNr, 0x00, late[i].isMark, late[i].timeStamp);
                nRx++;
                late[i] = late.back();
                late.pop_back();
            } else i++;
        }

        bool fb = false;
        float retVal = -1.0f;
        if (rx->isFeedback(tNtpRx) &&
            (tNtpRx - rx->getLastFeedbackT() > rx->getRtcpFbInterval() || rx->checkIfFlushAck())) {
            int fbSize = 0;
            if (rx->createStandardizedFeedback(tNtpRx, false, buf, fbSize)) {
                uint64_t f0 = fbCount ? instructions_now() : 0;
                tx->incomingStandardizedFeedback(tNtp, buf, fbSize);
                if (fbCount) fbIns += instructions_now() - f0;
                nFb++;
                while (rx->isOooDetected()) {
                    rx->createStandardizedFeedbackOoo(tNtpRx, false, buf, fbSize);
                    f0 = fbCount ? instructions_now() : 0;
                    tx->incomingStandardizedFeedback(tNtp, buf, fbSize);
                    if (fbCount) fbIns += instructions_now() - f0;
                    nFb++;
                }
                fb = true;
            }
        }

        if (newData || fb || (nextCall >= 0 && t >= nextCall)) {
            for (int guard = 0; guard < 64; guard++) {
                uint32_t s = 0;
                retVal = tx->isOkToTransmit(tNtp, s);
                if (retVal != 0.0f) break;
                void* pkt = 0;
                int size;
                uint32_t ssrcOut;
                uint16_t sn;
                bool mark;
                uint32_t ts;
                float rqd = q->getDelay(float(tNtp / 65536.0));
                if (!q->sendPacket(&pkt, size, ssrcOut, sn, mark, ts)) break;
                tx->addTransmitted(tNtp, ssrc, size, sn, mark, rqd, ts);
                nSent++;
                // Bottleneck
                double start = linkFree > t ? linkFree : t;
                double qd = start - t;
                if (qd > 0.4 || urand() < loss) {
                    nLost++;
                    continue;
                }
                linkFree = start + size * 8.0 / rateBps;
                Pkt p{t, linkFree + rttMs * 1e-3, size, sn, ts, mark, qd};
                if (reorder > 0 && urand() < reorder) {
                    p.tArrive += 0.004 + 0.004 * urand();
                    late.push_back(p);
                } else {
                    link.push_back(p);
                }
            }
            if (retVal > 0.0f) nextCall = t + retVal;
            else nextCall = -1.0;
        }

        if (t >= nextSample) {
            nextSample += 0.05;
            float estQ = tx->getStatisticsItem(AVG_QUEUE_DELAY);
            float srtt = tx->getSRtt();
            int cwnd = tx->getCwnd();
            float br = tx->getTargetBitrate(tNtp, ssrc);
            double trueQ = (linkFree > t ? linkFree - t : 0.0);
            sumEst += estQ;
            sumTrue += trueQ;
            sumBr += br;
            sumAbsErr += fabs(trueQ - estQ);
            trueSamples.push_back(trueQ);
            nSamples++;
            uint64_t vals[3] = {(uint64_t)llround(estQ * 1e4), (uint64_t)cwnd, (uint64_t)llround(br)};
            for (int i = 0; i < 3; i++) { traceHash ^= vals[i]; traceHash *= 1099511628211ULL; }
            if (traceOut)
                printf("trace t=%.2f est_q=%.4f true_q=%.4f br=%.0f cwnd=%d srtt=%.4f\n", t, estQ, trueQ, br, cwnd, srtt);
        }

        // Jump to the next step where something can happen
        double tn = nextFrame < nextSample ? nextFrame : nextSample;
        if (!link.empty() && link.front().tArrive < tn) tn = link.front().tArrive;
        for (size_t i = 0; i < late.size(); i++)
            if (late[i].tArrive < tn) tn = late[i].tArrive;
        if (nextCall >= 0 && nextCall < tn) tn = nextCall;
        bool soon = false;
        if (rx->isFeedback(tNtpRx)) {
            if (rx->checkIfFlushAck()) soon = true;
            else {
                int32_t wait = int32_t(rx->getLastFeedbackT() + rx->getRtcpFbInterval() + 1 - tNtpRx);
                double tf = t + (wait > 0 ? wait : 0) / 65536.0 / (1.0 + driftPpm * 1e-6);
                if (tf < tn) tn = tf;
            }
        }
        nextN = n + 1;
        if (!soon) {
            double c = ceil(tn * 65536.0 / tick);
            if (c > double(nextN)) nextN = (uint64_t)c;
        }
    }
    uint64_t ins1 = instructions_now();
    (void)lastTrueQ;

    std::vector<double> s = trueSamples;
    std::sort(s.begin(), s.end());
    double p95 = s.empty() ? 0 : s[(size_t)(0.95 * (s.size() - 1))];
    double ns = nSamples > 0 ? nSamples : 1;
    printf("mean_est_qdelay_ms=%.3f\n", 1000 * sumEst / ns);
    printf("mean_true_qdelay_ms=%.3f\n", 1000 * sumTrue / ns);
    printf("p95_true_qdelay_ms=%.3f\n", 1000 * p95);
    printf("mean_abs_err_ms=%.3f\n", 1000 * sumAbsErr / ns);
    printf("mean_target_kbps=%.1f\n", sumBr / ns / 1000);
    printf("sent=%ld received=%ld dropped=%ld\n", nSent, nRx, nLost);
    printf("trace_hash=%016llx\n", (unsigned long long)traceHash);
    if (ins1 > ins0 && nRx > 0)
        printf("instructions_per_rx_packet=%.0f\n", double(ins1 - ins0) / double(nRx));
    if (fbCount && nRx > 0) {
        // bracket overhead: two back-to-back reads
        uint64_t ov = UINT64_MAX;
        for (int i = 0; i < 64; i++) {
            uint64_t a = instructions_now();
            uint64_t b = instructions_now();
            if (b - a < ov) ov = b - a;
        }
        double net = double(fbIns) - double(ov) * double(nFb);
        printf("feedback_instructions_per_rx_packet=%.0f feedbacks=%llu bracket=%llu\n", net / double(nRx),
               (unsigned long long)nFb, (unsigned long long)ov);
    }
    return 0;
}
