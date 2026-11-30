/*

 This file is part of Butterworth Filter Design, a pair C++ classes and an
 accompanying suite of unit tests for designing high order Butterworth IIR &
 EQ filters using the bilinear transform.
 The generated filter coefficients are split out into cascaded biquad sections,
 for easy use in your garden variety biquad or second-order section (SOS).

 Reference: http://en.wikipedia.org/wiki/Butterworth_filter
 http://www.musicdsp.org/files/Audio-EQ-Cookbook.txt


 Copyright (C) 2013,  iroro orife

 This program is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with this program.  If not, see <http://www.gnu.org/licenses/>.

 */


#ifndef FILTER_TRANSITION_H
#define FILTER_TRANSITION_H

#include <cstddef>
#include "Biquad.h"
#include "Butterworth.h"


// FilterTransition
//
// Glitch-free automation of Butterworth low/high pass settings on interleaved
// float PCM (e.g. podcast automation lanes riding cutoff and order).
//
// Swapping coefficients on a live BiquadChain drags the old topology's
// internal state into the new filter, and resetting the chain drops the
// output to silence. Instead, when a change reaches its absolute frame, the
// new setting's chain is started from zero state and warmed with the most
// recent H frames of the *raw input* (oldest to newest; near the stream head
// only the available history is used). The old and new branches are then
// crossfaded over F frames, the new branch weighing j/F at fade frame
// j = 1..F (F == 0 switches immediately). Both branches are scaled by the
// overallGain returned with their coefficients.
//
// Usage model:
//  * init() reserves all resources up front: the history window H, the
//    maximum number of biquad sections per setting and the maximum number of
//    queued (not yet applied) changes.
//  * The control thread prepares settings (coefficient design happens here,
//    never on the audio thread) and submits them between process() calls via
//    requestChange()/requestLowPass()/requestHighPass(), in non-decreasing
//    absolute frame order. Requests that do not fit the reserved capacities
//    are rejected and leave the current state untouched.
//  * The audio thread calls process() with interleaved float PCM. It performs
//    no allocation and no coefficient design. Every channel owns its private
//    history and filter state, so output depends only on absolute frame
//    numbers, never on how the stream is split into blocks.
//  * A change requested while a transition is still running is deferred, in
//    request order, to the next free output frame, and is warmed with the raw
//    input that precedes its actual start frame.
//
// Only positive even order lowpass and highpass settings (cascaded
// second-order sections, order/2 sections each) are accepted by the
// convenience designers.

class FilterTransition {

public:

    FilterTransition()
    : channels(0), historyCap(0), sectionCap(0), changeCap(0), ready(false),
      absFrame(0), lastRequestFrame(0), hasRequests(false),
      curGain(1.0), newGain(1.0), hasCurrent(false), transitioning(false),
      transStart(0), transFade(0), queueHead(0), queueSize(0){
    }

    ~FilterTransition(){
    }


    // Reserve all resources. historyFrames is the warm-up window H (raw input
    // frames kept per channel), sectionCapacity the maximum number of biquad
    // sections per filter setting, changeCapacity the maximum number of
    // queued, not yet applied changes.
    bool init(int numChannels, int historyFrames, int sectionCapacity, int changeCapacity){
        if(ready) return false;
        if(numChannels <= 0 || historyFrames < 0 || sectionCapacity <= 0 || changeCapacity <= 0)
            return false;

        channels = numChannels;
        historyCap = historyFrames;
        sectionCap = sectionCapacity;
        changeCap = changeCapacity;

        history.assign((size_t)historyCap * (size_t)channels, 0.0f);
        curChains.assign(channels, BiquadChain(sectionCap));
        newChains.assign(channels, BiquadChain(sectionCap));
        curCoeffs.assign(sectionCap, Biquad());
        newCoeffs.assign(sectionCap, Biquad());
        queue.assign(changeCap, PendingChange());
        for(int i = 0; i < changeCap; i++)
            queue[i].coeffs.assign(sectionCap, Biquad());

        ready = true;
        return true;
    }


    // Control-thread entry point: submit a prepared setting (coefficients
    // designed offline, e.g. via Butterworth::loPass/hiPass) to be applied at
    // absoluteFrame, crossfading over fadeFrames output frames (0 switches
    // immediately). Requests must arrive in non-decreasing absoluteFrame
    // order. Returns false, leaving the current state untouched, when the
    // request does not fit the reserved capacities.
    bool requestChange(const Biquad * coeffs, int numSections, double overallGain,
                       long long absoluteFrame, int fadeFrames){
        if(!ready) return false;
        if(!coeffs) return false;
        if(numSections <= 0 || numSections > sectionCap) return false;
        if(absoluteFrame < 0 || fadeFrames < 0) return false;
        if(hasRequests && absoluteFrame < lastRequestFrame) return false;
        if(queueSize >= changeCap) return false;

        PendingChange & slot = queue[(queueHead + queueSize) % changeCap];
        for(int i = 0; i < numSections; i++)
            slot.coeffs[i] = coeffs[i];
        slot.numSections = numSections;
        slot.gain = overallGain;
        slot.frame = absoluteFrame;
        slot.fade = fadeFrames;
        queueSize++;

        lastRequestFrame = absoluteFrame;
        hasRequests = true;
        return true;
    }


    // Convenience designers for positive even order Butterworth low/high pass
    // (order/2 cascaded second-order sections). Other orders are rejected.
    bool requestLowPass(double fs, double cutoff, int order,
                        long long absoluteFrame, int fadeFrames){
        return requestDesigned(true, fs, cutoff, order, absoluteFrame, fadeFrames);
    }

    bool requestHighPass(double fs, double cutoff, int order,
                         long long absoluteFrame, int fadeFrames){
        return requestDesigned(false, fs, cutoff, order, absoluteFrame, fadeFrames);
    }


    // Audio-thread entry point: frameCount frames of interleaved float PCM,
    // numChannels samples per frame. Applies queued changes at their absolute
    // frame. No allocation, no coefficient design.
    void process(const float * input, float * output, int frameCount){
        if(!ready) return;

        for(int i = 0; i < frameCount; i++){
            long long t = absFrame;

            // Start queued changes whose frame has arrived. A change queued
            // while a transition runs waits for the next free output frame; a
            // zero-frame fade commits in place so the loop can pick up a
            // further change due at the same frame.
            while(!transitioning && queueSize > 0 && queue[queueHead].frame <= t){
                startTransition(queue[queueHead], t);
                queueHead = (queueHead + 1) % changeCap;
                queueSize--;
                if(transFade > 0) transitioning = true;
                else commitTransition();
            }

            if(transitioning){
                int j = (int)(t - transStart) + 1;          // 1 .. transFade
                double w = (double)j / (double)transFade;   // new branch weight
                double oldW = 1.0 - w;
                for(int ch = 0; ch < channels; ch++){
                    float x = input[(size_t)i * channels + ch];
                    float oldSample = x, newSample = 0.0f;
                    if(hasCurrent)
                        curChains[ch].processBiquad(&x, &oldSample, 1, 1, &curCoeffs[0]);
                    newChains[ch].processBiquad(&x, &newSample, 1, 1, &newCoeffs[0]);
                    double oldOut = hasCurrent ? curGain * oldSample : (double)oldSample;
                    double newOut = newGain * newSample;
                    output[(size_t)i * channels + ch] = (float)(oldW * oldOut + w * newOut);
                }
                if(j == transFade){
                    commitTransition();
                    transitioning = false;
                }
            }
            else if(hasCurrent){
                for(int ch = 0; ch < channels; ch++){
                    float x = input[(size_t)i * channels + ch], y = 0.0f;
                    curChains[ch].processBiquad(&x, &y, 1, 1, &curCoeffs[0]);
                    output[(size_t)i * channels + ch] = (float)(curGain * y);
                }
            }
            else{
                // No setting applied yet: passthrough.
                for(int ch = 0; ch < channels; ch++)
                    output[(size_t)i * channels + ch] = input[(size_t)i * channels + ch];
            }

            // Record the raw input for future warm-up runs.
            if(historyCap > 0){
                size_t slot = (size_t)(t % historyCap) * (size_t)channels;
                for(int ch = 0; ch < channels; ch++)
                    history[slot + ch] = input[(size_t)i * channels + ch];
            }
            absFrame = t + 1;
        }
    }


    long long framesProcessed() const { return absFrame; }
    bool transitionInProgress() const { return transitioning; }
    int pendingChanges() const { return queueSize; }


private:

    struct PendingChange {
        vector<Biquad> coeffs;   // sectionCap entries reserved, first numSections used
        int numSections;
        double gain;
        long long frame;
        int fade;
        PendingChange() : numSections(0), gain(1.0), frame(0), fade(0) {}
    };

    int channels, historyCap, sectionCap, changeCap;
    bool ready;

    long long absFrame;          // absolute frame index of the next input frame
    long long lastRequestFrame;  // enforces non-decreasing submission order
    bool hasRequests;

    vector<float> history;       // ring buffer: historyCap frames x channels of raw input

    vector<BiquadChain> curChains, newChains;  // two branches per channel
    vector<Biquad> curCoeffs, newCoeffs;
    double curGain, newGain;
    bool hasCurrent, transitioning;
    long long transStart;
    int transFade;

    vector<PendingChange> queue; // ring buffer of capacity changeCap
    int queueHead, queueSize;


    bool requestDesigned(bool lowPass, double fs, double cutoff, int order,
                         long long absoluteFrame, int fadeFrames){
        if(!ready) return false;
        if(order <= 0 || (order & 1) != 0) return false;  // positive even orders only
        if(order / 2 > sectionCap) return false;

        Butterworth butterworth;
        vector<Biquad> coeffs;
        double gain = 0.0;
        bool ok = lowPass ? butterworth.loPass(fs, cutoff, 0.0, order, coeffs, gain)
                          : butterworth.hiPass(fs, cutoff, 0.0, order, coeffs, gain);
        if(!ok) return false;
        return requestChange(&coeffs[0], (int)coeffs.size(), gain, absoluteFrame, fadeFrames);
    }


    // Reset the idle branch and warm it from zero state with the most recent
    // raw input frames (oldest to newest). Near the stream head fewer than H
    // frames exist and only those are used.
    void startTransition(const PendingChange & change, long long startFrame){
        int numSections = change.numSections;
        for(int s = 0; s < numSections; s++)
            newCoeffs[s] = change.coeffs[s];
        newGain = change.gain;
        transStart = startFrame;
        transFade = change.fade;

        long long warm = startFrame < (long long)historyCap ? startFrame : (long long)historyCap;
        for(int ch = 0; ch < channels; ch++){
            newChains[ch].resize(numSections);
            newChains[ch].reset();
            for(long long f = 0; f < warm; f++){
                size_t slot = (size_t)((startFrame - warm + f) % historyCap) * (size_t)channels + ch;
                float x = history[slot], y = 0.0f;
                newChains[ch].processBiquad(&x, &y, 1, 1, &newCoeffs[0]);
            }
        }
    }


    void commitTransition(){
        curChains.swap(newChains);
        curCoeffs.swap(newCoeffs);
        curGain = newGain;
        hasCurrent = true;
    }
};

#endif // FILTER_TRANSITION_H
