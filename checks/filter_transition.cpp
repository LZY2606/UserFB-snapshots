// Offline checks for FilterTransition: glitch-free automation of Butterworth
// low/high pass settings on interleaved float PCM. No audio device involved;
// expected outputs are rendered by letting every branch run independently
// from its own actual start frame and history window on the raw input.

#include <cmath>
#include <cstdio>
#include <vector>
#include "Butterworth.h"
#include "FilterTransition.h"
#include "task_review/check.h"

namespace {

const double kFs = 48000.0;
const double kPi = 3.14159265358979323846;

struct RefChange {
    long long frame;
    int fade;
    std::vector<Biquad> coeffs;
    double gain;
};

bool design(bool lowPass, double cutoff, int order, std::vector<Biquad> & coeffs, double & gain){
    Butterworth butterworth;
    gain = 0.0;
    return lowPass ? butterworth.loPass(kFs, cutoff, 0.0, order, coeffs, gain)
                   : butterworth.hiPass(kFs, cutoff, 0.0, order, coeffs, gain);
}

// Stereo test signal, left and right deliberately different.
void genStereo(float * buf, int frames){
    for(int t = 0; t < frames; t++){
        buf[2 * t]     = (float)(0.60 * sin(2.0 * kPi * 330.0 * t / kFs)
                               + 0.20 * sin(2.0 * kPi * 5200.0 * t / kFs));
        buf[2 * t + 1] = (float)(0.50 * sin(2.0 * kPi * 170.0 * t / kFs + 0.7)
                               + 0.25 * sin(2.0 * kPi * 7400.0 * t / kFs));
    }
}

// Actual start frames: a change requested while a transition runs is deferred
// to the next free output frame, in request order.
std::vector<long long> resolveStarts(const std::vector<RefChange> & reqs){
    std::vector<long long> starts(reqs.size());
    long long nextFree = 0;
    for(size_t k = 0; k < reqs.size(); k++){
        starts[k] = reqs[k].frame < nextFree ? nextFree : reqs[k].frame;
        nextFree = starts[k] + reqs[k].fade;
    }
    return starts;
}

// Reference render: every branch gets fresh zero-state BiquadChains (one per
// channel), is warmed with up to H raw input frames from before its actual
// start frame, and is then driven by the raw input for the rest of the
// stream. Branches are mixed with the fade weights (new branch weighs j/F at
// fade frame j = 1..F) and every branch carries the overallGain returned
// with its coefficients.
void renderReference(const float * input, float * output, int frames, int numChannels,
                     long long history, const std::vector<RefChange> & reqs){
    std::vector<long long> start = resolveStarts(reqs);
    size_t branchCount = reqs.size();
    size_t total = (size_t)frames * (size_t)numChannels;

    std::vector<std::vector<float> > branchOut(branchCount, std::vector<float>(total, 0.0f));
    std::vector<float> scratch(total, 0.0f);

    for(size_t k = 0; k < branchCount; k++){
        int numSections = (int)reqs[k].coeffs.size();
        std::vector<BiquadChain> chains;
        for(int ch = 0; ch < numChannels; ch++)
            chains.push_back(BiquadChain(numSections));

        long long warm = start[k] < history ? start[k] : history;
        for(int ch = 0; ch < numChannels; ch++){
            if(warm > 0)
                chains[ch].processBiquad(input + (start[k] - warm) * numChannels + ch,
                                         scratch.data() + ch, numChannels, (int)warm,
                                         reqs[k].coeffs.data());
            chains[ch].processBiquad(input + start[k] * numChannels + ch,
                                     branchOut[k].data() + start[k] * numChannels + ch,
                                     numChannels, (int)(frames - start[k]),
                                     reqs[k].coeffs.data());
        }
    }

    for(int t = 0; t < frames; t++){
        long long k = -1;
        for(size_t i = 0; i < branchCount; i++)
            if(start[i] <= t) k = (long long)i;
        for(int ch = 0; ch < numChannels; ch++){
            size_t idx = (size_t)t * numChannels + ch;
            if(k < 0){
                output[idx] = input[idx];
                continue;
            }
            long long j = t - start[k] + 1;
            const RefChange & cur = reqs[k];
            if(cur.fade > 0 && j <= cur.fade){
                double w = (double)j / (double)cur.fade;
                double oldW = 1.0 - w;
                double oldOut = (k == 0) ? (double)input[idx]
                                         : reqs[k - 1].gain * branchOut[k - 1][idx];
                double newOut = cur.gain * branchOut[k][idx];
                output[idx] = (float)(oldW * oldOut + w * newOut);
            }
            else{
                output[idx] = (float)(cur.gain * branchOut[k][idx]);
            }
        }
    }
}

void runBlocked(FilterTransition & ft, const float * in, float * out,
                int frames, int numChannels, int block){
    for(int off = 0; off < frames; off += block){
        int n = frames - off < block ? frames - off : block;
        ft.process(in + (size_t)off * numChannels, out + (size_t)off * numChannels, n);
    }
}

bool sameOutput(const float * a, const float * b, size_t n){
    for(size_t i = 0; i < n; i++)
        if(a[i] != b[i]) return false;
    return true;
}


//******************************************************************************
// normal
//******************************************************************************

int normal_crossfade_mid_block(){
    const int frames = 100, block = 25, H = 32;
    std::vector<float> in(frames * 2), out(frames * 2), ref(frames * 2);
    genStereo(in.data(), frames);

    std::vector<Biquad> lp; double lpGain;
    TASK_CHECK(design(true, 1800.0, 4, lp, lpGain));
    TASK_CHECK(lp.size() == 2 && lpGain > 0.0);

    FilterTransition ft;
    TASK_CHECK(ft.init(2, H, 4, 4));
    TASK_CHECK(ft.requestChange(lp.data(), (int)lp.size(), lpGain, 37, 16));

    std::vector<RefChange> reqs;
    reqs.push_back({37, 16, lp, lpGain});
    renderReference(in.data(), ref.data(), frames, 2, H, reqs);

    runBlocked(ft, in.data(), out.data(), frames, 2, block);
    TASK_CHECK(sameOutput(out.data(), ref.data(), out.size()));
    TASK_CHECK(!sameOutput(out.data(), in.data(), out.size()));  // filter is audibly active
    TASK_CHECK(ft.framesProcessed() == frames);
    TASK_CHECK(!ft.transitionInProgress());
    TASK_CHECK(ft.pendingChanges() == 0);
    return 0;
}

// Offline example, no audio device: stereo stream with different left/right
// content, a crossfade spanning several 16-frame blocks, plus one queued
// change that has to wait for the first fade to finish.
int normal_queued_transition_across_blocks(){
    const int frames = 128, block = 16, H = 24;
    std::vector<float> in(frames * 2), out(frames * 2), ref(frames * 2);
    genStereo(in.data(), frames);

    std::vector<Biquad> lp, hp; double lpGain, hpGain;
    TASK_CHECK(design(true, 1500.0, 4, lp, lpGain));
    TASK_CHECK(design(false, 4000.0, 2, hp, hpGain));

    FilterTransition ft;
    TASK_CHECK(ft.init(2, H, 4, 4));
    TASK_CHECK(ft.requestChange(lp.data(), (int)lp.size(), lpGain, 30, 20));  // fade: frames 30..49
    TASK_CHECK(ft.requestChange(hp.data(), (int)hp.size(), hpGain, 35, 8));   // requested mid-fade

    std::vector<RefChange> reqs;
    reqs.push_back({30, 20, lp, lpGain});
    reqs.push_back({35, 8, hp, hpGain});
    std::vector<long long> starts = resolveStarts(reqs);
    TASK_CHECK(starts[0] == 30);
    TASK_CHECK(starts[1] == 50);  // queued change deferred to the next free output frame

    renderReference(in.data(), ref.data(), frames, 2, H, reqs);
    runBlocked(ft, in.data(), out.data(), frames, 2, block);
    TASK_CHECK(sameOutput(out.data(), ref.data(), out.size()));
    TASK_CHECK(ft.framesProcessed() == frames);
    TASK_CHECK(ft.pendingChanges() == 0);

    std::printf("example: %d stereo frames in %d-frame blocks, fade frames 30..49, "
                "queued change applied at frame 50; L[30]=%.6f L[50]=%.6f\n",
                frames, block, (double)out[60], (double)out[100]);
    return 0;
}

int normal_block_size_invariance(){
    const int frames = 128, H = 24;
    std::vector<float> in(frames * 2), ref(frames * 2);
    genStereo(in.data(), frames);

    std::vector<Biquad> lp, hp; double lpGain, hpGain;
    TASK_CHECK(design(true, 1500.0, 4, lp, lpGain));
    TASK_CHECK(design(false, 4000.0, 2, hp, hpGain));

    std::vector<RefChange> reqs;
    reqs.push_back({30, 20, lp, lpGain});
    reqs.push_back({35, 8, hp, hpGain});
    renderReference(in.data(), ref.data(), frames, 2, H, reqs);

    // The same PCM and the same requests must render identically no matter
    // how the stream is chopped into process() blocks.
    const int blocks[] = {1, 7, 16, 64, 128};
    for(size_t bi = 0; bi < sizeof(blocks) / sizeof(blocks[0]); bi++){
        FilterTransition ft;
        TASK_CHECK(ft.init(2, H, 4, 4));
        TASK_CHECK(ft.requestChange(lp.data(), (int)lp.size(), lpGain, 30, 20));
        TASK_CHECK(ft.requestChange(hp.data(), (int)hp.size(), hpGain, 35, 8));
        std::vector<float> out(frames * 2);
        runBlocked(ft, in.data(), out.data(), frames, 2, blocks[bi]);
        TASK_CHECK(sameOutput(out.data(), ref.data(), out.size()));
    }
    return 0;
}


//******************************************************************************
// boundary
//******************************************************************************

int boundary_stream_head_and_block_edge_events(){
    const int frames = 96, block = 16, H = 32;
    std::vector<float> in(frames * 2), out(frames * 2), ref(frames * 2);
    genStereo(in.data(), frames);

    std::vector<Biquad> lp2, hp2, lp4; double g2l, g2h, g4l;
    TASK_CHECK(design(true, 2000.0, 2, lp2, g2l));
    TASK_CHECK(design(false, 3000.0, 2, hp2, g2h));
    TASK_CHECK(design(true, 900.0, 4, lp4, g4l));

    FilterTransition ft;
    TASK_CHECK(ft.init(2, H, 4, 4));
    // frame 0: stream head, warm-up window is empty.
    TASK_CHECK(ft.requestChange(lp2.data(), (int)lp2.size(), g2l, 0, 10));
    // frame 20: immediate switch (F = 0), warm-up uses the 20 available
    // frames, fewer than H = 32.
    TASK_CHECK(ft.requestChange(hp2.data(), (int)hp2.size(), g2h, 20, 0));
    // frame 48: lands exactly on a 16-frame block boundary.
    TASK_CHECK(ft.requestChange(lp4.data(), (int)lp4.size(), g4l, 48, 6));

    std::vector<RefChange> reqs;
    reqs.push_back({0, 10, lp2, g2l});
    reqs.push_back({20, 0, hp2, g2h});
    reqs.push_back({48, 6, lp4, g4l});
    renderReference(in.data(), ref.data(), frames, 2, H, reqs);

    runBlocked(ft, in.data(), out.data(), frames, 2, block);
    TASK_CHECK(sameOutput(out.data(), ref.data(), out.size()));
    TASK_CHECK(ft.framesProcessed() == frames);
    TASK_CHECK(!ft.transitionInProgress());
    return 0;
}

int boundary_capacity_rejection_preserves_state(){
    const int frames = 40, H = 16;
    std::vector<float> in(frames * 2), out(frames * 2), ref(frames * 2);
    genStereo(in.data(), frames);

    std::vector<Biquad> lp2, hp2; double lpGain, hpGain;
    TASK_CHECK(design(true, 2000.0, 2, lp2, lpGain));
    TASK_CHECK(design(false, 3000.0, 2, hp2, hpGain));

    FilterTransition bad;
    TASK_CHECK(!bad.init(0, H, 2, 2));   // no channels
    TASK_CHECK(!bad.init(2, H, 0, 2));   // no section capacity

    FilterTransition ft;
    TASK_CHECK(ft.init(2, H, 2, 2));     // 2 sections per setting, 2 queued changes
    TASK_CHECK(!ft.init(2, H, 2, 2));    // already initialised

    TASK_CHECK(ft.requestChange(lp2.data(), 1, lpGain, 10, 4));
    TASK_CHECK(!ft.requestChange(lp2.data(), 1, lpGain, 5, 4));   // decreasing frame
    std::vector<Biquad> threeSections(3);
    TASK_CHECK(!ft.requestChange(threeSections.data(), 3, 1.0, 12, 4));  // over section capacity
    TASK_CHECK(!ft.requestLowPass(kFs, 1000.0, 0, 12, 4));               // non-positive order
    TASK_CHECK(!ft.requestLowPass(kFs, 1000.0, 3, 12, 4));               // odd order
    TASK_CHECK(!ft.requestHighPass(kFs, 1000.0, 6, 12, 4));              // 3 sections > capacity 2
    TASK_CHECK(ft.requestChange(hp2.data(), 1, hpGain, 20, 0));
    TASK_CHECK(!ft.requestChange(lp2.data(), 1, lpGain, 30, 4));  // change queue full
    TASK_CHECK(ft.pendingChanges() == 2);

    // Only the two accepted requests may take effect.
    std::vector<RefChange> reqs;
    reqs.push_back({10, 4, lp2, lpGain});
    reqs.push_back({20, 0, hp2, hpGain});
    renderReference(in.data(), ref.data(), frames, 2, H, reqs);

    runBlocked(ft, in.data(), out.data(), frames, 2, 8);
    TASK_CHECK(sameOutput(out.data(), ref.data(), out.size()));
    TASK_CHECK(ft.pendingChanges() == 0);
    return 0;
}


//******************************************************************************
// compatibility
//******************************************************************************

int compatibility_legacy_biquad_chain_still_works(){
    // The old coefficient design and single-track BiquadChain usage are
    // unchanged, and the chain can now be destroyed through its header
    // declared destructor.
    std::vector<Biquad> coefficients; double gain = 0.0;
    Butterworth butterworth;
    TASK_CHECK(butterworth.loPass(48000, 1800, 0, 4, coefficients, gain));
    TASK_CHECK(coefficients.size() == 2 && std::isfinite(gain) && gain > 0);

    std::vector<Biquad> hp; double hpGain = 0.0;
    Butterworth butterworth2;
    TASK_CHECK(butterworth2.hiPass(48000, 3000, 0, 2, hp, hpGain));
    TASK_CHECK(hp.size() == 1 && std::isfinite(hpGain) && hpGain > 0);

    float x[40] = {}, a[40] = {}, c[40] = {};
    x[0] = 1;
    BiquadChain * once = new BiquadChain(2);
    BiquadChain * split = new BiquadChain(2);
    once->processBiquad(x, a, 1, 40, coefficients.data());
    split->processBiquad(x, c, 1, 17, coefficients.data());
    split->processBiquad(x + 17, c + 17, 1, 23, coefficients.data());
    delete once;    // exercises BiquadChain::~BiquadChain
    delete split;
    TASK_CHECK(std::abs(a[1]) > 0);
    TASK_CHECK(sameOutput(a, c, 40));
    return 0;
}

int compatibility_passthrough_and_overall_gain(){
    const int frames = 64;
    std::vector<float> in(frames * 2), out(frames * 2);
    genStereo(in.data(), frames);

    // No requests submitted: bit-exact passthrough.
    FilterTransition passthrough;
    TASK_CHECK(passthrough.init(2, 16, 2, 2));
    passthrough.process(in.data(), out.data(), frames);
    TASK_CHECK(sameOutput(out.data(), in.data(), out.size()));

    // A setting applied at frame 0 with F = 0 must match the legacy chain
    // scaled by the returned overallGain, per channel, on interleaved PCM.
    std::vector<Biquad> lp; double lpGain;
    TASK_CHECK(design(true, 1200.0, 2, lp, lpGain));

    FilterTransition ft;
    TASK_CHECK(ft.init(2, 16, 2, 2));
    TASK_CHECK(ft.requestChange(lp.data(), (int)lp.size(), lpGain, 0, 0));
    std::vector<float> got(frames * 2);
    ft.process(in.data(), got.data(), frames);

    std::vector<float> legacy(frames * 2);
    BiquadChain left(1), right(1);
    left.processBiquad(in.data(), legacy.data(), 2, frames, lp.data());
    right.processBiquad(in.data() + 1, legacy.data() + 1, 2, frames, lp.data());
    std::vector<float> expect(frames * 2);
    for(size_t i = 0; i < expect.size(); i++)
        expect[i] = (float)(lpGain * legacy[i]);
    TASK_CHECK(sameOutput(got.data(), expect.data(), got.size()));
    TASK_CHECK(!sameOutput(got.data(), legacy.data(), got.size()));  // gain really applied
    return 0;
}

} // anonymous namespace


const struct task_case task_cases[] = {
    { "normal", "crossfade_mid_block", normal_crossfade_mid_block },
    { "normal", "queued_transition_across_blocks", normal_queued_transition_across_blocks },
    { "normal", "block_size_invariance", normal_block_size_invariance },
    { "boundary", "stream_head_and_block_edge_events", boundary_stream_head_and_block_edge_events },
    { "boundary", "capacity_rejection_preserves_state", boundary_capacity_rejection_preserves_state },
    { "compatibility", "legacy_biquad_chain_still_works", compatibility_legacy_biquad_chain_still_works },
    { "compatibility", "passthrough_and_overall_gain", compatibility_passthrough_and_overall_gain },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
