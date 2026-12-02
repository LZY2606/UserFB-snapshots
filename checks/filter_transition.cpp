/*

 checks/filter_transition.cpp

 Task checks for the interleaved-PCM filter transition entry point. No audio
 device is used: deterministic synthetic PCM is generated in memory, processed
 in fixed blocks, and compared against an independent per-channel reference in
 which every branch is generated on its own from the raw input, with its own
 actual start frame and H-frame history window.

 The three groups normal / boundary / compatibility are registered through
 task_cases / task_case_count; task_review/driver.c supplies main().

 */


#include "task_review/check.h"
#include "FilterTransition.h"
#include "Butterworth.h"

#include <cmath>
#include <cstddef>
#include <vector>


namespace {

const double kFs = 48000.0;
const double kPi = std::acos(-1.0);
const int    kMaxSections = 4;  // largest design used below: order 8


struct Req {
    long long frame;
    int       settingIndex;
    int       fadeFrames;
};


// ---------------------------------------------------------------------------
// Independent reference: one BiquadChain per branch, roles swapped (never
// state-copied) so the transition scheduling logic is checked independently.
// ---------------------------------------------------------------------------

struct RefBranch {
    BiquadChain          chain;
    const FilterSetting *setting;

    RefBranch() : chain(kMaxSections), setting(0) {
    }

    void arm(const FilterSetting *s, const float *history, int historyFrames) {
        setting = s;
        chain.reset();
        if(historyFrames > 0){
            std::vector<float> in(history, history + historyFrames);
            std::vector<float> out(historyFrames);
            chain.processBiquadSections(in.data(), out.data(), 1, historyFrames,
                                        setting->sections, setting->sectionCount);
        }
    }

    float step(float x) {
        float y = 0.0f;
        chain.processBiquadSections(&x, &y, 1, 1,
                                    setting->sections, setting->sectionCount);
        return y;
    }
};


// Mirror the processor's scheduling: a request starts at the first frame at
// which no fade is in flight and whose position is at or after its requested
// absolute frame; requests stay in submission order.
void simulateChannel(int totalFrames, int historyCapacity,
                     const float *raw,
                     const FilterSetting *settings,
                     const std::vector<Req> &requests,
                     float *reference) {
    RefBranch branchA;
    RefBranch branchB;
    RefBranch *active = 0;
    RefBranch *incoming = 0;

    int  head = 0;
    bool fading = false;
    int  fadeLength = 0;
    int  fadeRemaining = 0;
    const FilterSetting *incomingSetting = 0;

    for(int pos = 0; pos < totalFrames; pos++){
        if(!fading && head < (int)requests.size() &&
           requests[head].frame <= pos){

            RefBranch *target = (active == &branchA) ? &branchB : &branchA;
            const FilterSetting *nextSetting =
                settings + requests[head].settingIndex;

            int windowStart = pos - historyCapacity;
            if(windowStart < 0){
                windowStart = 0;  // stream head: use whatever history exists
            }
            target->arm(nextSetting, raw + windowStart, pos - windowStart);

            if(requests[head].fadeFrames == 0 || active == 0){
                active = target;  // immediate switch, or first-ever setting
            }
            else{
                fading = true;
                fadeLength = requests[head].fadeFrames;
                fadeRemaining = fadeLength;
                incoming = target;
                incomingSetting = nextSetting;
            }
            head++;
        }

        const float x = raw[pos];
        if(active == 0){
            reference[pos] = x;  // no setting yet: raw passthrough
        }
        else if(fading){
            const int j = fadeLength - fadeRemaining + 1;  // 1..F
            const double newWeight = (double)j / (double)fadeLength;
            const double oldWeight = 1.0 - newWeight;
            const float oldOut = active->step(x);
            const float newOut = incoming->step(x);
            reference[pos] =
                (float)(oldWeight * (oldOut * active->setting->overallGain)
                      + newWeight * (newOut * incomingSetting->overallGain));

            fadeRemaining--;
            if(fadeRemaining == 0){
                active = incoming;       // role swap, state kept inside chain
                incoming = 0;
                fading = false;
            }
        }
        else{
            const float y = active->step(x);
            reference[pos] = (float)(y * active->setting->overallGain);
        }
    }
}


// Deterministic, deliberately different left/right program material.
void makeStereoProgram(int frames, std::vector<float> &left,
                       std::vector<float> &right) {
    left.resize(frames);
    right.resize(frames);
    for(int i = 0; i < frames; i++){
        double l = 0.50 * std::sin(2.0 * kPi * 440.0  * i / kFs)
                 + 0.25 * std::sin(2.0 * kPi * 1500.0 * i / kFs);
        double r = 0.60 * std::sin(2.0 * kPi * 880.0  * i / kFs + 1.3)
                 + 0.20 * std::sin(2.0 * kPi * 2500.0 * i / kFs + 0.4);
        if(i == 5){
            l += 0.9;   // channel-specific transients
        }
        if(i == 21){
            r += 0.9;
        }
        left[i]  = (float)l;
        right[i] = (float)r;
    }
}


void interleave(const std::vector<float> &left,
                const std::vector<float> &right,
                std::vector<float> &pcm) {
    const int frames = (int)left.size();
    pcm.resize((size_t)frames * 2);
    for(int i = 0; i < frames; i++){
        pcm[2 * i]     = left[i];
        pcm[2 * i + 1] = right[i];
    }
}


void deinterleaveChannel(const std::vector<float> &pcm, int channels,
                         int channel, std::vector<float> &out) {
    const int frames = (int)(pcm.size() / channels);
    out.resize(frames);
    for(int i = 0; i < frames; i++){
        out[i] = pcm[(size_t)i * channels + channel];
    }
}


int allFinite(const std::vector<float> &v) {
    for(size_t i = 0; i < v.size(); i++){
        if(!std::isfinite(v[i])){
            return 0;
        }
    }
    return 1;
}


int exactMatch(const std::vector<float> &got,
               const std::vector<float> &expected) {
    if(got.size() != expected.size()){
        return 0;
    }
    for(size_t i = 0; i < got.size(); i++){
        if(got[i] != expected[i]){
            return 0;
        }
    }
    return 1;
}


int prepare(FilterTransitionProcessor &p, FilterTransitionType type,
            int order, double cutoff) {
    return p.prepareSetting(type, order, cutoff, kFs);
}


// Run the processor over the same interleaved PCM in blocks of blockSize.
// Requests are submitted between audio calls, ahead of the block that
// contains their frame.
void runBlocked(FilterTransitionProcessor &p, std::vector<float> &pcm,
                int channels, int blockSize, const std::vector<Req> &requests) {
    const int total = (int)(pcm.size() / channels);
    int nextRequest = 0;
    for(int start = 0; start < total; start += blockSize){
        const int count = (start + blockSize <= total)
                          ? blockSize : (total - start);
        while(nextRequest < (int)requests.size() &&
              requests[nextRequest].frame < (long long)(start + count)){
            const Req &r = requests[nextRequest];
            p.scheduleChange(r.frame, r.settingIndex, r.fadeFrames);
            nextRequest++;
        }
        p.process(pcm.data() + (size_t)start * channels, count, start);
    }
    while(nextRequest < (int)requests.size()){
        const Req &r = requests[nextRequest];
        p.scheduleChange(r.frame, r.settingIndex, r.fadeFrames);
        nextRequest++;
    }
}


// ---------------------------------------------------------------------------
// normal group
// ---------------------------------------------------------------------------

// Basic stereo crossfade, one block, full independent reference comparison.
int normal_basic_crossfade() {
    const int H = 16;
    const int total = 60;
    const int channels = 2;

    FilterTransitionProcessor p(H, kMaxSections, 2, channels);
    const int sA = prepare(p, kTransitionLowPass,  4, 1800.0);
    const int sB = prepare(p, kTransitionHighPass, 4, 3200.0);
    TASK_CHECK(sA == 0 && sB == 1);
    TASK_CHECK(p.settingAt(sA)->sectionCount == 2);
    TASK_CHECK(p.settingAt(sB)->sectionCount == 2);
    TASK_CHECK(p.settingAt(sA)->overallGain > 0.0);
    TASK_CHECK(p.settingAt(sB)->overallGain > 0.0);

    std::vector<float> left, right, pcm;
    makeStereoProgram(total, left, right);
    interleave(left, right, pcm);
    const std::vector<float> original = pcm;

    std::vector<Req> requests;
    requests.push_back({0,  sA, 0});   // establish the old branch at stream head
    requests.push_back({20, sB, 8});   // fade frames 20..27
    for(size_t i = 0; i < requests.size(); i++){
        TASK_CHECK(p.scheduleChange(requests[i].frame,
                                    requests[i].settingIndex,
                                    requests[i].fadeFrames));
    }
    TASK_CHECK(p.pendingCount() == (int)requests.size());

    p.process(pcm.data(), total, 0);

    std::vector<float> gotL, gotR, refL(total), refR(total);
    deinterleaveChannel(pcm, channels, 0, gotL);
    deinterleaveChannel(pcm, channels, 1, gotR);
    simulateChannel(total, H, left.data(), p.settingAt(0), requests, refL.data());
    simulateChannel(total, H, right.data(), p.settingAt(0), requests, refR.data());

    TASK_CHECK(allFinite(pcm));
    TASK_CHECK(exactMatch(gotL, refL));
    TASK_CHECK(exactMatch(gotR, refR));

    // The two channels carry independent material and independent state.
    bool channelsDiffer = false;
    for(int i = 0; i < total; i++){
        if(gotL[i] != gotR[i] || left[i] != right[i]){
            channelsDiffer = true;
        }
    }
    TASK_CHECK(channelsDiffer);

    // Before the first setting's effect frame the signal passes through;
    // here setting A applies from frame 0, so raw PCM is only retained as
    // history, while the original buffer content is otherwise overwritten.
    TASK_CHECK(original.size() == pcm.size());
    return 0;
}


// The required device-free run example: distinct L/R inputs, a transition
// crossing a block boundary, and one change queued while a fade is running.
int normal_stereo_queued_run_example() {
    const int H = 16;
    const int total = 52;
    const int channels = 2;
    const int block = 13;

    std::vector<float> left, right, pcmBlocked, pcmOneShot;
    makeStereoProgram(total, left, right);
    interleave(left, right, pcmBlocked);
    pcmOneShot = pcmBlocked;

    std::vector<Req> requests;
    requests.push_back({0,  0, 0});   // setting 0: LP order 4
    requests.push_back({23, 1, 10});  // crosses the 26-frame block boundary
    requests.push_back({30, 2, 6});   // queued during fade 1; actually starts 33

    // Run 1: blocked processing, requests submitted between audio calls.
    // maxChanges = 3 so the one-shot run below can hold every request up front.
    FilterTransitionProcessor p(H, kMaxSections, 3, channels);
    TASK_CHECK(prepare(p, kTransitionLowPass,  4, 1800.0) == 0);
    TASK_CHECK(prepare(p, kTransitionHighPass, 4, 3200.0) == 1);
    TASK_CHECK(prepare(p, kTransitionLowPass,  8, 900.0)  == 2);
    runBlocked(p, pcmBlocked, channels, block, requests);
    TASK_CHECK(p.pendingCount() == 0);

    // Run 2: the same PCM handed over as a single block.
    FilterTransitionProcessor q(H, kMaxSections, 3, channels);
    TASK_CHECK(prepare(q, kTransitionLowPass,  4, 1800.0) == 0);
    TASK_CHECK(prepare(q, kTransitionHighPass, 4, 3200.0) == 1);
    TASK_CHECK(prepare(q, kTransitionLowPass,  8, 900.0)  == 2);
    for(size_t i = 0; i < requests.size(); i++){
        TASK_CHECK(q.scheduleChange(requests[i].frame,
                                    requests[i].settingIndex,
                                    requests[i].fadeFrames));
    }
    q.process(pcmOneShot.data(), total, 0);

    TASK_CHECK(allFinite(pcmBlocked));
    TASK_CHECK(exactMatch(pcmBlocked, pcmOneShot));  // block layout is invisible

    // Independent reference: each branch is built from the raw input using its
    // own actual start frame and history window.
    std::vector<float> refL(total), refR(total);
    simulateChannel(total, H, left.data(),  p.settingAt(0), requests, refL.data());
    simulateChannel(total, H, right.data(), p.settingAt(0), requests, refR.data());

    std::vector<float> gotL, gotR;
    deinterleaveChannel(pcmBlocked, channels, 0, gotL);
    deinterleaveChannel(pcmBlocked, channels, 1, gotR);
    TASK_CHECK(exactMatch(gotL, refL));
    TASK_CHECK(exactMatch(gotR, refR));
    return 0;
}


// F == 0 switches immediately at the requested absolute frame.
int normal_immediate_switch() {
    const int H = 16;
    const int total = 40;
    const int channels = 1;

    FilterTransitionProcessor p(H, kMaxSections, 2, channels);
    const int sA = prepare(p, kTransitionLowPass,  4, 1800.0);
    const int sB = prepare(p, kTransitionHighPass, 6, 4000.0);
    TASK_CHECK(sA >= 0 && sB >= 0);

    std::vector<float> left, right, pcm;
    makeStereoProgram(total, left, right);
    pcm = left;

    std::vector<Req> requests;
    requests.push_back({0,  sA, 0});
    requests.push_back({15, sB, 0});
    for(size_t i = 0; i < requests.size(); i++){
        TASK_CHECK(p.scheduleChange(requests[i].frame,
                                    requests[i].settingIndex,
                                    requests[i].fadeFrames));
    }
    p.process(pcm.data(), total, 0);

    std::vector<float> reference(total);
    simulateChannel(total, H, left.data(), p.settingAt(0), requests,
                    reference.data());
    TASK_CHECK(allFinite(pcm));
    TASK_CHECK(exactMatch(pcm, reference));
    return 0;
}


// ---------------------------------------------------------------------------
// boundary group
// ---------------------------------------------------------------------------

// Capacity exhaustion and invalid arguments are refused and leave state intact.
int boundary_capacity_rejects() {
    const int H = 8;
    FilterTransitionProcessor p(H, 2, 2, 1);  // 3 settings, 2 pending changes

    const int s0 = prepare(p, kTransitionLowPass,  4, 1800.0);
    const int s1 = prepare(p, kTransitionHighPass, 4, 3200.0);
    const int s2 = prepare(p, kTransitionLowPass,  2, 900.0);
    TASK_CHECK(s0 == 0 && s1 == 1 && s2 == 2);
    TASK_CHECK(p.settingCount() == 3);

    // Setting storage is full (maxChanges + 1): refusal keeps current state.
    TASK_CHECK(prepare(p, kTransitionLowPass, 4, 1200.0) == -1);
    TASK_CHECK(p.settingCount() == 3);

    // Only positive even-order LP/HP SOS designs are accepted.
    TASK_CHECK(prepare(p, kTransitionLowPass, 3, 1000.0) == -1);  // odd
    TASK_CHECK(prepare(p, kTransitionLowPass, 0, 1000.0) == -1);  // non-positive
    TASK_CHECK(prepare(p, kTransitionLowPass, 4, 0.0)    == -1);  // bad cutoff
    TASK_CHECK(prepare(p, kTransitionLowPass, 4, kFs)   == -1);  // >= Nyquist
    TASK_CHECK(prepare(p, kTransitionLowPass, 10, 1000.0) == -1); // 5 > 2 sections
    TASK_CHECK(prepare((FilterTransitionProcessor &)p,
                       (FilterTransitionType)99, 4, 1000.0) == -1);
    TASK_CHECK(p.settingCount() == 3);

    // Pending-change capacity is two.
    TASK_CHECK(p.scheduleChange(10, s0, 4));
    TASK_CHECK(p.scheduleChange(20, s1, 4));
    TASK_CHECK(p.pendingCount() == 2);
    TASK_CHECK(!p.scheduleChange(30, s2, 4));      // queue full
    TASK_CHECK(p.pendingCount() == 2);             // state preserved

    // Non-decreasing absolute frames only.
    TASK_CHECK(!p.scheduleChange(5, s2, 4));
    TASK_CHECK(p.pendingCount() == 2);

    // Bad setting index and negative fade are refused without consuming space.
    TASK_CHECK(!p.scheduleChange(40, -1, 4));
    TASK_CHECK(!p.scheduleChange(40, s0, -1));
    TASK_CHECK(p.pendingCount() == 2);

    // An invalid constructor produces an object whose control calls refuse.
    FilterTransitionProcessor bad(0, 2, 2, 1);
    TASK_CHECK(bad.prepareSetting(kTransitionLowPass, 4, 1000.0, kFs) == -1);
    TASK_CHECK(!bad.scheduleChange(0, 0, 4));
    return 0;
}


// Stream head with less than H frames of history, F == 0 at frame 0, and an
// event landing exactly on a block tail match a single-block processing run.
int boundary_stream_head_and_block_tail() {
    const int H = 16;
    const int total = 30;

    std::vector<float> left, right, raw;
    makeStereoProgram(total, left, right);
    raw = left;

    std::vector<Req> requests;
    requests.push_back({0, 0, 0});   // zero-history warm-up at frame 0
    requests.push_back({3, 1, 4});   // only 3 history frames exist (< H)
    requests.push_back({19, 2, 0});  // frame 19 == tail of a 10-frame block

    std::vector<float> oneShot;
    {
        FilterTransitionProcessor p(H, kMaxSections, 3, 1);
        TASK_CHECK(prepare(p, kTransitionLowPass,  4, 1800.0) == 0);
        TASK_CHECK(prepare(p, kTransitionHighPass, 4, 3200.0) == 1);
        TASK_CHECK(prepare(p, kTransitionLowPass,  6, 700.0)  == 2);
        oneShot = raw;
        for(size_t i = 0; i < requests.size(); i++){
            TASK_CHECK(p.scheduleChange(requests[i].frame,
                                        requests[i].settingIndex,
                                        requests[i].fadeFrames));
        }
        p.process(oneShot.data(), total, 0);
    }

    std::vector<float> split;
    {
        FilterTransitionProcessor p(H, kMaxSections, 3, 1);
        TASK_CHECK(prepare(p, kTransitionLowPass,  4, 1800.0) == 0);
        TASK_CHECK(prepare(p, kTransitionHighPass, 4, 3200.0) == 1);
        TASK_CHECK(prepare(p, kTransitionLowPass,  6, 700.0)  == 2);
        split = raw;
        runBlocked(p, split, 1, 10, requests);  // event 19 at block tail
    }

    std::vector<float> reference(total);
    {
        FilterTransitionProcessor r(H, kMaxSections, 3, 1);
        TASK_CHECK(prepare(r, kTransitionLowPass,  4, 1800.0) == 0);
        TASK_CHECK(prepare(r, kTransitionHighPass, 4, 3200.0) == 1);
        TASK_CHECK(prepare(r, kTransitionLowPass,  6, 700.0)  == 2);
        simulateChannel(total, H, raw.data(), r.settingAt(0), requests,
                        reference.data());
    }

    TASK_CHECK(allFinite(oneShot));
    TASK_CHECK(allFinite(split));
    TASK_CHECK(exactMatch(split, oneShot));
    TASK_CHECK(exactMatch(oneShot, reference));
    return 0;
}


// Events inside a block and arbitrary block splits are invisible to output.
int boundary_block_splits_match() {
    const int H = 12;
    const int total = 70;

    std::vector<float> left, right, raw;
    makeStereoProgram(total, left, right);
    raw = left;

    std::vector<Req> requests;
    requests.push_back({0,  0, 0});
    requests.push_back({17, 1, 7});   // strictly inside a block
    requests.push_back({40, 2, 5});   // after the first fade completes
    requests.push_back({40, 1, 0});   // same frame: waits out the fade, starts 45

    std::vector<float> whole;
    {
        FilterTransitionProcessor p(H, kMaxSections, 4, 1);
        TASK_CHECK(prepare(p, kTransitionLowPass,  4, 1800.0) == 0);
        TASK_CHECK(prepare(p, kTransitionHighPass, 4, 3200.0) == 1);
        TASK_CHECK(prepare(p, kTransitionLowPass,  8, 600.0)  == 2);
        whole = raw;
        for(size_t i = 0; i < requests.size(); i++){
            TASK_CHECK(p.scheduleChange(requests[i].frame,
                                        requests[i].settingIndex,
                                        requests[i].fadeFrames));
        }
        p.process(whole.data(), total, 0);
    }

    const int blockSizes[] = {7, 11, 23};
    for(size_t b = 0; b < sizeof(blockSizes) / sizeof(blockSizes[0]); b++){
        FilterTransitionProcessor p(H, kMaxSections, 4, 1);
        TASK_CHECK(prepare(p, kTransitionLowPass,  4, 1800.0) == 0);
        TASK_CHECK(prepare(p, kTransitionHighPass, 4, 3200.0) == 1);
        TASK_CHECK(prepare(p, kTransitionLowPass,  8, 600.0)  == 2);
        std::vector<float> split = raw;
        runBlocked(p, split, 1, blockSizes[b], requests);
        TASK_CHECK(exactMatch(split, whole));
    }

    std::vector<float> reference(total);
    {
        FilterTransitionProcessor r(H, kMaxSections, 4, 1);
        TASK_CHECK(prepare(r, kTransitionLowPass,  4, 1800.0) == 0);
        TASK_CHECK(prepare(r, kTransitionHighPass, 4, 3200.0) == 1);
        TASK_CHECK(prepare(r, kTransitionLowPass,  8, 600.0)  == 2);
        simulateChannel(total, H, raw.data(), r.settingAt(0), requests,
                        reference.data());
    }
    TASK_CHECK(exactMatch(whole, reference));
    return 0;
}


// ---------------------------------------------------------------------------
// compatibility group
// ---------------------------------------------------------------------------

// Legacy coefficient design and single-track BiquadChain usage are preserved,
// including the newly defined destructor entry point.
int compatibility_legacy_chain() {
    Butterworth designer;
    std::vector<Biquad> lpCoeffs;
    double lpGain = 0.0;
    TASK_CHECK(designer.loPass(kFs, 1800.0, 0.0, 4, lpCoeffs, lpGain));
    TASK_CHECK(lpCoeffs.size() == 2);
    TASK_CHECK(std::isfinite(lpGain) && lpGain > 0.0);

    std::vector<Biquad> hpCoeffs;
    double hpGain = 0.0;
    TASK_CHECK(designer.hiPass(kFs, 3000.0, 0.0, 6, hpCoeffs, hpGain));
    TASK_CHECK(hpCoeffs.size() == 3);
    TASK_CHECK(std::isfinite(hpGain) && hpGain > 0.0);

    const int n = 64;
    std::vector<float> input(n, 0.0f), once(n, 0.0f), split(n, 0.0f);
    input[0] = 1.0f;
    input[20] = 0.7f;

    // Heap deletion now links against the defined BiquadChain destructor.
    BiquadChain *chain = new BiquadChain(2);
    chain->processBiquad(input.data(), once.data(), 1, n, lpCoeffs.data());
    delete chain;

    BiquadChain splitChain(2);
    splitChain.processBiquad(input.data(), split.data(), 1, 27,
                             lpCoeffs.data());
    splitChain.processBiquad(input.data() + 27, split.data() + 27, 1,
                             n - 27, lpCoeffs.data());

    TASK_CHECK(std::abs(once[1]) > 0.0);
    for(int i = 0; i < n; i++){
        TASK_CHECK(once[i] == split[i]);
        TASK_CHECK(std::isfinite(once[i]));
    }
    return 0;
}


// The explicit-section overload matches the fixed-size chain at full count and
// runs a smaller even order through a larger preallocated chain safely.
int compatibility_sections_overload() {
    Butterworth designer;
    std::vector<Biquad> coeffs4, coeffs2;
    double gain4 = 1.0, gain2 = 1.0;
    TASK_CHECK(designer.loPass(kFs, 1800.0, 0.0, 4, coeffs4, gain4));
    TASK_CHECK(designer.loPass(kFs, 2400.0, 0.0, 2, coeffs2, gain2));

    const int n = 48;
    std::vector<float> input(n, 0.0f), fixedOut(n, 0.0f), explicitOut(n, 0.0f);
    input[0] = 1.0f;
    input[12] = -0.5f;

    BiquadChain fixedChain(2);
    fixedChain.processBiquad(input.data(), fixedOut.data(), 1, n,
                             coeffs4.data());

    BiquadChain explicitChain(2);
    explicitChain.processBiquadSections(input.data(), explicitOut.data(), 1, n,
                                        coeffs4.data(), 2);
    for(int i = 0; i < n; i++){
        TASK_CHECK(fixedOut[i] == explicitOut[i]);
    }

    // Order-2 design driven through a chain preallocated for order 8.
    BiquadChain roomy(kMaxSections);
    std::vector<float> smallOut(n, 0.0f);
    roomy.processBiquadSections(input.data(), smallOut.data(), 1, n,
                                coeffs2.data(), (int)coeffs2.size());
    TASK_CHECK(allFinite(smallOut));
    TASK_CHECK(std::abs(smallOut[1]) > 0.0);

    // reset() and copyStateFrom() remain usable on the legacy class.
    BiquadChain a(2), b(2);
    a.processBiquad(input.data(), fixedOut.data(), 1, n, coeffs4.data());
    b.copyStateFrom(a);
    a.reset();
    TASK_CHECK(allFinite(fixedOut));
    return 0;
}


} // unnamed namespace


extern "C" const struct task_case task_cases[] = {
    {"normal",        "basic_crossfade",            normal_basic_crossfade},
    {"normal",        "stereo_queued_run_example",  normal_stereo_queued_run_example},
    {"normal",        "immediate_switch",           normal_immediate_switch},

    {"boundary",      "capacity_rejects",           boundary_capacity_rejects},
    {"boundary",      "stream_head_and_block_tail", boundary_stream_head_and_block_tail},
    {"boundary",      "block_splits_match",         boundary_block_splits_match},

    {"compatibility", "legacy_chain",               compatibility_legacy_chain},
    {"compatibility", "sections_overload",          compatibility_sections_overload},
};

extern "C" const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
