/*

 FilterTransition.h

 A processing entry point for interleaved floating-point PCM that applies
 Butterworth low-pass / high-pass filter changes scheduled by absolute frame.

 The control thread designs and prepares filter settings ahead of time; the
 audio thread only copies precomputed second-order sections in and out of
 fixed-capacity storage, so process() neither allocates memory nor designs
 coefficients.

 A filter change does not swap coefficients into a running BiquadChain (that
 would inherit the old topology's internal delay state, while resetting it
 would cause an audible gap). Instead a second, zero-state branch is warmed up
 on the most recent H frames of the same raw input, old to new, and the two
 branches are crossfaded over F frames. Each channel keeps its own input
 history and filter state.

 The implementation is header-only (all methods inline) so the entry point is
 available to every translation unit that includes this header; FilterTransition.cpp
 only includes the header and stays empty for builds that compile every source.

 Copyright (C) 2013,  iroro orife
 This program is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 */


#ifndef FILTER_TRANSITION_H
#define FILTER_TRANSITION_H

#include "Biquad.h"
#include "Butterworth.h"

#include <new>
#include <cmath>
#include <cstddef>


// Only positive even-order low-pass and high-pass designs, realized as
// cascaded second-order sections, are accepted.
enum FilterTransitionType {
    kTransitionLowPass  = 0,
    kTransitionHighPass = 1
};


// A fully prepared filter setting. The sections point into processor-owned
// storage allocated up front; they remain valid for the processor's lifetime.
struct FilterSetting {
    int                  order;        // positive, even
    FilterTransitionType type;
    double               cutoff;       // Hz
    double               sampleRate;   // Hz
    double               overallGain;  // Butterworth overall gain
    int                  sectionCount; // order / 2
    Biquad *             sections;     // sectionCount valid entries
};


class FilterTransitionProcessor {

public:

    // historyCapacity: per-channel raw-input history frames (H), > 0
    // maxSections:     maximum biquad sections per setting (order / 2), > 0
    // maxChanges:      maximum queued filter changes, > 0
    // channels:        interleaved channel count, > 0
    //
    // Up to (maxChanges + 1) settings can be prepared: one active setting plus
    // one setting per queued change. All storage is allocated here, on the
    // control thread, never inside process().
    inline FilterTransitionProcessor(int historyCapacity, int maxSections,
                                     int maxChanges, int channels);
    inline ~FilterTransitionProcessor();

    // ---- Control-thread API -------------------------------------------------

    // Design a Butterworth setting and store it. Returns the setting index,
    // or -1 when the arguments are invalid or setting storage is full.
    // A rejected call leaves all existing settings and requests untouched.
    inline int prepareSetting(FilterTransitionType type, int order,
                              double cutoff, double sampleRate);

    // Schedule a prepared setting at an absolute frame with an F-frame
    // crossfade (F == 0 switches immediately). Frames must be submitted in
    // non-decreasing order. Returns false and preserves current state when the
    // request is invalid or pending-change capacity is exhausted.
    inline bool scheduleChange(long long frame, int settingIndex, int fadeFrames);

    inline int settingCount() const;
    inline int pendingCount() const;
    inline const FilterSetting * settingAt(int index) const;

    // ---- Audio-thread API ---------------------------------------------------

    // Process frameCount interleaved float frames beginning at absolute frame
    // frameIndex; successive calls must advance frameIndex by frameCount.
    // Allocates no memory and designs no coefficients.
    inline void process(float * interleaved, int frameCount, long long frameIndex);

private:

    struct Channel;
    struct Request {
        long long frame;
        int       settingIndex;
        int       fadeFrames;
        bool      used;
    };

    bool constructed;
    int  historyCapacity;   // H
    int  maxSections;
    int  maxChanges;
    int  channels;
    int  settingCapacity;   // maxChanges + 1
    int  settingsUsed;

    FilterSetting * settings;    // settingCapacity entries
    Biquad *        sectionPool; // settingCapacity * maxSections entries
    Request *       pending;     // maxChanges entries, ring buffer
    int             pendingHead;
    int             pendingUsed;
    long long       lastSubmittedFrame;

    Channel *       channelState;
    float *         warmupScratch; // historyCapacity input entries, shared serially
    float *         warmupOutput;  // historyCapacity output entries for warm-up runs

    // Setting currently driving the active branch (-1 before the first
    // application: raw input is passed through); pendingSettingIndex is the
    // setting feeding the incoming branch while a fade is running.
    int             currentSettingIndex;
    int             pendingSettingIndex;

    // Crossfade timing, shared by every channel of an interleaved block.
    bool      fading;
    int       fadeLength;
    int       fadeRemaining;

    inline bool popDueRequest(long long position, Request & out);
    inline void armNewBranch(int settingIndex, long long position);
    inline void completeSwap();

    // Not copyable: owns raw arrays and BiquadChains.
    FilterTransitionProcessor(const FilterTransitionProcessor &);
    FilterTransitionProcessor & operator=(const FilterTransitionProcessor &);
};


// Per-channel state: a raw-input history ring plus two independent filter
// branches, each with its own BiquadChain delay state.
struct FilterTransitionProcessor::Channel {
    float *      history;       // H raw input samples, ring buffer
    int          historyCount;  // valid entries, saturates at H
    int          historyHead;   // index of the oldest stored sample
    BiquadChain  active;
    BiquadChain  incoming;

    Channel() : history(0), historyCount(0), historyHead(0) {
    }
};


inline FilterTransitionProcessor::FilterTransitionProcessor(int historyCapacity_,
                                                            int maxSections_,
                                                            int maxChanges_,
                                                            int channels_)
    : constructed(false),
      historyCapacity(0),
      maxSections(0),
      maxChanges(0),
      channels(0),
      settingCapacity(0),
      settingsUsed(0),
      settings(0),
      sectionPool(0),
      pending(0),
      pendingHead(0),
      pendingUsed(0),
      lastSubmittedFrame(0),
      channelState(0),
      warmupScratch(0),
      warmupOutput(0),
      currentSettingIndex(-1),
      pendingSettingIndex(-1),
      fading(false),
      fadeLength(0),
      fadeRemaining(0) {

    if(historyCapacity_ <= 0 || maxSections_ <= 0 ||
       maxChanges_ <= 0 || channels_ <= 0){
        return;
    }

    historyCapacity = historyCapacity_;
    maxSections     = maxSections_;
    maxChanges      = maxChanges_;
    channels        = channels_;
    settingCapacity = maxChanges + 1;

    settings      = new(std::nothrow) FilterSetting[settingCapacity];
    sectionPool   = new(std::nothrow) Biquad[(size_t)settingCapacity * maxSections];
    pending       = new(std::nothrow) Request[maxChanges];
    channelState  = new(std::nothrow) Channel[channels];
    warmupScratch = new(std::nothrow) float[historyCapacity];
    warmupOutput  = new(std::nothrow) float[historyCapacity];

    if(!settings || !sectionPool || !pending || !channelState ||
       !warmupScratch || !warmupOutput){
        delete[] settings;
        delete[] sectionPool;
        delete[] pending;
        delete[] channelState;
        delete[] warmupScratch;
        delete[] warmupOutput;
        settings = 0;
        sectionPool = 0;
        pending = 0;
        channelState = 0;
        warmupScratch = 0;
        warmupOutput = 0;
        return;
    }

    for(int i = 0; i < settingCapacity; i++){
        settings[i].order        = 0;
        settings[i].type         = kTransitionLowPass;
        settings[i].cutoff       = 0.0;
        settings[i].sampleRate   = 0.0;
        settings[i].overallGain  = 1.0;
        settings[i].sectionCount = 0;
        settings[i].sections     = sectionPool + (size_t)i * maxSections;
    }

    for(int i = 0; i < maxChanges; i++){
        pending[i].used = false;
        pending[i].frame = 0;
        pending[i].settingIndex = -1;
        pending[i].fadeFrames = 0;
    }

    bool channelsOk = true;
    for(int c = 0; c < channels; c++){
        channelState[c].history = new(std::nothrow) float[historyCapacity];
        if(!channelState[c].history){
            channelsOk = false;
            break;
        }
        // Both branches are preallocated for the largest supported order;
        // resize()/reset() allocate only here, on the constructing thread.
        channelState[c].active.resize(maxSections);
        channelState[c].active.reset();
        channelState[c].incoming.resize(maxSections);
        channelState[c].incoming.reset();
    }

    if(!channelsOk){
        for(int c = 0; c < channels; c++){
            delete[] channelState[c].history;
            channelState[c].history = 0;
        }
        delete[] settings;
        delete[] sectionPool;
        delete[] pending;
        delete[] channelState;
        delete[] warmupScratch;
        delete[] warmupOutput;
        settings = 0;
        sectionPool = 0;
        pending = 0;
        channelState = 0;
        warmupScratch = 0;
        warmupOutput = 0;
        return;
    }

    constructed = true;
}


inline FilterTransitionProcessor::~FilterTransitionProcessor(){
    if(channelState){
        for(int c = 0; c < channels; c++){
            delete[] channelState[c].history;
        }
    }
    delete[] channelState;
    delete[] warmupScratch;
    delete[] warmupOutput;
    delete[] pending;
    delete[] sectionPool;
    delete[] settings;
}


inline int FilterTransitionProcessor::settingCount() const {
    return constructed ? settingsUsed : 0;
}


inline int FilterTransitionProcessor::pendingCount() const {
    return constructed ? pendingUsed : 0;
}


inline const FilterSetting * FilterTransitionProcessor::settingAt(int index) const {
    if(!constructed || index < 0 || index >= settingsUsed){
        return 0;
    }
    return &settings[index];
}


inline int FilterTransitionProcessor::prepareSetting(FilterTransitionType type,
                                                     int order,
                                                     double cutoff,
                                                     double sampleRate){
    if(!constructed){
        return -1;
    }
    if(order <= 0 || (order % 2) != 0){
        return -1;  // positive even orders only
    }
    if(type != kTransitionLowPass && type != kTransitionHighPass){
        return -1;
    }
    if(!(cutoff > 0.0) || !(sampleRate > 0.0) || !(cutoff < sampleRate * 0.5)){
        return -1;
    }
    const int sections = order / 2;
    if(sections > maxSections){
        return -1;  // filter-section capacity cannot be reserved
    }
    if(settingsUsed >= settingCapacity){
        return -1;  // setting storage full: refuse and keep current state
    }

    // Coefficient design happens here, on the control thread, never in process().
    Butterworth designer;
    std::vector<Biquad> designed;
    double gain = 1.0;
    bool ok;
    if(type == kTransitionLowPass){
        ok = designer.loPass(sampleRate, cutoff, 0.0, order, designed, gain);
    }
    else{
        ok = designer.hiPass(sampleRate, cutoff, 0.0, order, designed, gain);
    }
    if(!ok || (int)designed.size() != sections ||
       !std::isfinite(gain) || gain <= 0.0){
        return -1;
    }
    for(int i = 0; i < sections; i++){
        if(!std::isfinite(designed[i].b0) || !std::isfinite(designed[i].b1) ||
           !std::isfinite(designed[i].b2) || !std::isfinite(designed[i].a1) ||
           !std::isfinite(designed[i].a2)){
            return -1;
        }
    }

    const int index = settingsUsed++;
    FilterSetting & slot = settings[index];
    slot.order        = order;
    slot.type         = type;
    slot.cutoff       = cutoff;
    slot.sampleRate   = sampleRate;
    slot.overallGain  = gain;
    slot.sectionCount = sections;
    for(int i = 0; i < sections; i++){
        slot.sections[i] = designed[i];
    }
    return index;
}


inline bool FilterTransitionProcessor::scheduleChange(long long frame,
                                                      int settingIndex,
                                                      int fadeFrames){
    if(!constructed){
        return false;
    }
    if(settingIndex < 0 || settingIndex >= settingsUsed){
        return false;
    }
    if(fadeFrames < 0){
        return false;
    }
    if(frame < lastSubmittedFrame){
        return false;  // requests must be non-decreasing in absolute frame
    }
    if(pendingUsed >= maxChanges){
        return false;  // pending-change capacity full: refuse and keep state
    }

    const int slot = (pendingHead + pendingUsed) % maxChanges;
    pending[slot].frame        = frame;
    pending[slot].settingIndex = settingIndex;
    pending[slot].fadeFrames   = fadeFrames;
    pending[slot].used         = true;
    pendingUsed++;
    lastSubmittedFrame = frame;
    return true;
}


// Submissions are non-decreasing in frame, so the ring head always holds the
// earliest request. Pop it only when it is due at or before `position`.
inline bool FilterTransitionProcessor::popDueRequest(long long position,
                                                     Request & out){
    if(pendingUsed == 0){
        return false;
    }
    if(pending[pendingHead].frame > position){
        return false;
    }
    out = pending[pendingHead];
    pending[pendingHead].used = false;
    pendingHead = (pendingHead + 1) % maxChanges;
    pendingUsed--;
    return true;
}


// Bring the incoming branch of every channel to a zero-state-warmed condition
// for a transition starting at absolute frame `position`: reset the chain, then
// feed the most recent H raw-input frames (fewer at stream start), oldest to
// newest. The current frame is not part of the window; it is filtered live.
inline void FilterTransitionProcessor::armNewBranch(int settingIndex,
                                                    long long position){
    const FilterSetting & setting = settings[settingIndex];
    (void)position;

    for(int c = 0; c < channels; c++){
        Channel & ch = channelState[c];
        ch.incoming.reset();

        const int warm = ch.historyCount < historyCapacity
                         ? ch.historyCount : historyCapacity;
        for(int k = 0; k < warm; k++){
            const int ringIndex = (ch.historyHead + k) % historyCapacity;
            warmupScratch[k] = ch.history[ringIndex];  // oldest to newest
        }

        // Warm-up outputs land in warmupOutput and are discarded; only the
        // chain's resulting delay state matters.
        ch.incoming.processBiquadSections(warmupScratch, warmupOutput, 1, warm,
                                          setting.sections, setting.sectionCount);
    }
}


inline void FilterTransitionProcessor::completeSwap(){
    for(int c = 0; c < channels; c++){
        Channel & ch = channelState[c];
        // The incoming branch filtered every live frame during the fade; hand
        // its warmed, continuously updated delay state to the active branch.
        ch.active.copyStateFrom(ch.incoming);
    }
    fading = false;
    fadeRemaining = 0;
    fadeLength = 0;
    pendingSettingIndex = -1;
}


inline void FilterTransitionProcessor::process(float * interleaved, int frameCount,
                                               long long frameIndex){
    if(!constructed || frameCount <= 0 || !interleaved){
        return;
    }

    for(int n = 0; n < frameCount; n++){
        const long long position = frameIndex + n;
        float * frame = interleaved + (size_t)n * channels;

        // A transition may only start while no fade is in flight. A request
        // whose frame arrives during a fade stays queued and starts at the next
        // output frame on which the branches are free, in submission order.
        if(!fading){
            Request request;
            if(popDueRequest(position, request)){
                armNewBranch(request.settingIndex, position);

                if(request.fadeFrames == 0 || currentSettingIndex < 0){
                    // F == 0: immediate switch. With no prior setting there is
                    // no old branch to fade from, so apply immediately as well.
                    for(int c = 0; c < channels; c++){
                        channelState[c].active.copyStateFrom(
                            channelState[c].incoming);
                    }
                    currentSettingIndex = request.settingIndex;
                }
                else{
                    fadeLength          = request.fadeFrames;
                    fadeRemaining       = request.fadeFrames;
                    fading              = true;
                    pendingSettingIndex = request.settingIndex;
                }
            }
        }

        // Record raw input per channel before filtering, so a transition armed
        // later in this same block can include every frame up to its start.
        for(int c = 0; c < channels; c++){
            Channel & ch = channelState[c];
            if(ch.historyCount < historyCapacity){
                ch.history[ch.historyCount] = frame[c];
                ch.historyCount++;  // head stays 0 while the ring fills
            }
            else{
                ch.history[ch.historyHead] = frame[c];
                ch.historyHead = (ch.historyHead + 1) % historyCapacity;
            }
        }

        if(currentSettingIndex < 0){
            // No setting applied yet: pass the raw interleaved input through.
            continue;
        }

        if(fading){
            const FilterSetting & activeSettingRef   = settings[currentSettingIndex];
            const FilterSetting & incomingSettingRef = settings[pendingSettingIndex];
            // j runs 1..F over the fade frames; new-branch weight is j / F.
            const int j = fadeLength - fadeRemaining + 1;
            const double newWeight = (double)j / (double)fadeLength;
            const double oldWeight = 1.0 - newWeight;

            for(int c = 0; c < channels; c++){
                Channel & ch = channelState[c];
                float oldOut = 0.0f;
                float newOut = 0.0f;
                ch.active.processBiquadSections(&frame[c], &oldOut, channels, 1,
                                                activeSettingRef.sections,
                                                activeSettingRef.sectionCount);
                ch.incoming.processBiquadSections(&frame[c], &newOut, channels, 1,
                                                  incomingSettingRef.sections,
                                                  incomingSettingRef.sectionCount);
                // Each branch carries the overallGain returned with its own
                // coefficients.
                frame[c] = (float)(oldWeight * (oldOut * activeSettingRef.overallGain)
                                 + newWeight * (newOut * incomingSettingRef.overallGain));
            }

            fadeRemaining--;
            if(fadeRemaining == 0){
                const int applied = pendingSettingIndex;
                completeSwap();
                currentSettingIndex = applied;
            }
        }
        else{
            const FilterSetting & activeSettingRef = settings[currentSettingIndex];
            for(int c = 0; c < channels; c++){
                Channel & ch = channelState[c];
                float out = 0.0f;
                ch.active.processBiquadSections(&frame[c], &out, channels, 1,
                                                activeSettingRef.sections,
                                                activeSettingRef.sectionCount);
                frame[c] = (float)(out * activeSettingRef.overallGain);
            }
        }
    }
}


#endif // FILTER_TRANSITION_H
