//////////////////////////////////////////////////////////////////////////////
///
/// SoundTouch - main class for tempo/pitch/rate adjusting routines. 
///
/// Notes:
/// - Initialize the SoundTouch object instance by setting up the sound stream 
///   parameters with functions 'setSampleRate' and 'setChannels', then set 
///   desired tempo/pitch/rate settings with the corresponding functions.
///
/// - The SoundTouch class behaves like a first-in-first-out pipeline: The 
///   samples that are to be processed are fed into one of the pipe by calling
///   function 'putSamples', while the ready processed samples can be read 
///   from the other end of the pipeline with function 'receiveSamples'.
/// 
/// - The SoundTouch processing classes require certain sized 'batches' of 
///   samples in order to process the sound. For this reason the classes buffer 
///   incoming samples until there are enough of samples available for 
///   processing, then they carry out the processing step and consequently
///   make the processed samples available for outputting.
/// 
/// - For the above reason, the processing routines introduce a certain 
///   'latency' between the input and output, so that the samples input to
///   SoundTouch may not be immediately available in the output, and neither 
///   the amount of outputtable samples may not immediately be in direct 
///   relationship with the amount of previously input samples.
///
/// - The tempo/pitch/rate control parameters can be altered during processing.
///   Please notice though that they aren't currently protected by semaphores,
///   so in multi-thread application external semaphore protection may be
///   required.
///
/// - This class utilizes classes 'TDStretch' for tempo change (without modifying
///   pitch) and 'RateTransposer' for changing the playback rate (that is, both 
///   tempo and pitch in the same ratio) of the sound. The third available control 
///   'pitch' (change pitch but maintain tempo) is produced by a combination of
///   combining the two other controls.
///
/// Author        : Copyright (c) Olli Parviainen
/// Author e-mail : oparviai 'at' iki.fi
/// SoundTouch WWW: http://www.surina.net/soundtouch
///
////////////////////////////////////////////////////////////////////////////////
//
// Last changed  : $Date: 2014-01-05 16:40:22 -0500 (Sun, 05 Jan 2014) $
// File revision : $Revision: 4 $
//
// $Id: SoundTouch.cpp 177 2014-01-05 21:40:22Z oparviai $
//
////////////////////////////////////////////////////////////////////////////////
//
// License :
//
//  SoundTouch audio processing library
//  Copyright (c) Olli Parviainen
//
//  This library is free software; you can redistribute it and/or
//  modify it under the terms of the GNU Lesser General Public
//  License as published by the Free Software Foundation; either
//  version 2.1 of the License, or (at your option) any later version.
//
//  This library is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
//  Lesser General Public License for more details.
//
//  You should have received a copy of the GNU Lesser General Public
//  License along with this library; if not, write to the Free Software
//  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
//
////////////////////////////////////////////////////////////////////////////////

#include <assert.h>
#include <stdlib.h>
#include <memory.h>
#include <math.h>
#include <stdio.h>
#include <limits>
#include <stdexcept>

#include "SoundTouch.h"
#include "TDStretch.h"
#include "RateTransposer.h"
#include "cpu_detect.h"
#include "TracePipe.h"

using namespace soundtouch;

/// test if two floating point numbers are equal
#define TEST_FLOAT_EQUAL(a, b)  (fabs(a - b) < 1e-10)


/// Print library version string for autoconf
extern "C" void soundtouch_ac_test()
{
    printf("SoundTouch Version: %s\n",SOUNDTOUCH_VERSION);
} 


SoundTouch::SoundTouch()
{
    // Initialize rate transposer and tempo changer instances

    pRateTransposer = new RateTransposer();
    pTDStretch = TDStretch::newInstance();

    setOutPipe(pTDStretch);

    rate = tempo = 0;

    virtualPitch = 
    virtualRate = 
    virtualTempo = 1.0;

    calcEffectiveRateAndTempo();

    channels = 0;
    bSrateSet = FALSE;

    traceActive = false;
    traceInputSeen = false;
    traceFirstFrame = 0;
    traceNextFrame = 0;
    traceNumberExhausted = false;
}



SoundTouch::~SoundTouch()
{
    delete pRateTransposer;
    delete pTDStretch;
}



/// Get SoundTouch library version string
const char *SoundTouch::getVersionString()
{
    static const char *_version = SOUNDTOUCH_VERSION;

    return _version;
}


/// Get SoundTouch library version Id
uint SoundTouch::getVersionId()
{
    return SOUNDTOUCH_VERSION_ID;
}


// Sets the number of channels, 1 = mono, 2 = stereo
void SoundTouch::setChannels(uint numChannels)
{
    assertTraceNotLocked();
    /*if (numChannels != 1 && numChannels != 2)
    {
        //ST_THROW_RT_ERROR("Illegal number of channels");
		return;
    }*/
    channels = numChannels;
    pRateTransposer->setChannels((int)numChannels);
    pTDStretch->setChannels((int)numChannels);
}



// Sets new rate control value. Normal rate = 1.0, smaller values
// represent slower rate, larger faster rates.
void SoundTouch::setRate(float newRate)
{
    assertTraceNotLocked();
    virtualRate = newRate;
    calcEffectiveRateAndTempo();
}



// Sets new rate control value as a difference in percents compared
// to the original rate (-50 .. +100 %)
void SoundTouch::setRateChange(float newRate)
{
    assertTraceNotLocked();
    virtualRate = 1.0f + 0.01f * newRate;
    calcEffectiveRateAndTempo();
}



// Sets new tempo control value. Normal tempo = 1.0, smaller values
// represent slower tempo, larger faster tempo.
void SoundTouch::setTempo(float newTempo)
{
    assertTraceNotLocked();
    virtualTempo = newTempo;
    calcEffectiveRateAndTempo();
}



// Sets new tempo control value as a difference in percents compared
// to the original tempo (-50 .. +100 %)
void SoundTouch::setTempoChange(float newTempo)
{
    assertTraceNotLocked();
    virtualTempo = 1.0f + 0.01f * newTempo;
    calcEffectiveRateAndTempo();
}



// Sets new pitch control value. Original pitch = 1.0, smaller values
// represent lower pitches, larger values higher pitch.
void SoundTouch::setPitch(float newPitch)
{
    assertTraceNotLocked();
    virtualPitch = newPitch;
    calcEffectiveRateAndTempo();
}



// Sets pitch change in octaves compared to the original pitch
// (-1.00 .. +1.00)
void SoundTouch::setPitchOctaves(float newPitch)
{
    assertTraceNotLocked();
    virtualPitch = (float)exp(0.69314718056f * newPitch);
    calcEffectiveRateAndTempo();
}



// Sets pitch change in semi-tones compared to the original pitch
// (-12 .. +12)
void SoundTouch::setPitchSemiTones(int newPitch)
{
    setPitchOctaves((float)newPitch / 12.0f);
}



void SoundTouch::setPitchSemiTones(float newPitch)
{
    setPitchOctaves(newPitch / 12.0f);
}


// Calculates 'effective' rate and tempo values from the
// nominal control values.
void SoundTouch::calcEffectiveRateAndTempo()
{
    float oldTempo = tempo;
    float oldRate = rate;

    tempo = virtualTempo / virtualPitch;
    rate = virtualPitch * virtualRate;

    if (!TEST_FLOAT_EQUAL(rate,oldRate)) pRateTransposer->setRate(rate);
    if (!TEST_FLOAT_EQUAL(tempo, oldTempo)) pTDStretch->setTempo(tempo);

#ifndef SOUNDTOUCH_PREVENT_CLICK_AT_RATE_CROSSOVER
    if (rate <= 1.0f) 
    {
        if (output != pTDStretch) 
        {
            FIFOSamplePipe *tempoOut;

            assert(output == pRateTransposer);
            // move samples in the current output buffer to the output of pTDStretch
            tempoOut = pTDStretch->getOutput();
            tempoOut->moveSamples(*output);
            // move samples in pitch transposer's store buffer to tempo changer's input
            // deprecated : pTDStretch->moveSamples(*pRateTransposer->getStore());

            output = pTDStretch;
        }
    }
    else
#endif
    {
        if (output != pRateTransposer) 
        {
            FIFOSamplePipe *transOut;

            assert(output == pTDStretch);
            // move samples in the current output buffer to the output of pRateTransposer
            transOut = pRateTransposer->getOutput();
            transOut->moveSamples(*output);
            // move samples in tempo changer's input to pitch transposer's input
            pRateTransposer->moveSamples(*pTDStretch->getInput());

            output = pRateTransposer;
        }
    } 
}


// Sets sample rate.
void SoundTouch::setSampleRate(uint srate)
{
    assertTraceNotLocked();
    bSrateSet = TRUE;
    // set sample rate, leave other tempo changer parameters as they are.
    pTDStretch->setParameters((int)srate);
}


// Adds 'numSamples' pcs of samples from the 'samples' memory position into
// the input of the object.
void SoundTouch::putSamples(const SAMPLETYPE *samples, uint nSamples)
{
    if (bSrateSet == FALSE)
    {
        ST_THROW_RT_ERROR("SoundTouch : Sample rate not defined");
    }
    else if (channels == 0)
    {
        ST_THROW_RT_ERROR("SoundTouch : Number of channels not defined");
    }

    if (traceActive)
    {
        putTracedSamples(samples, nSamples);
        return;
    }

    // Transpose the rate of the new samples if necessary
    /* Bypass the nominal setting - can introduce a click in sound when tempo/pitch control crosses the nominal value...
    if (rate == 1.0f)
    {
        // The rate value is same as the original, simply evaluate the tempo changer.
        assert(output == pTDStretch);
        if (pRateTransposer->isEmpty() == 0)
        {
            // yet flush the last samples in the pitch transposer buffer
            // (may happen if 'rate' changes from a non-zero value to zero)
            pTDStretch->moveSamples(*pRateTransposer);
        }
        pTDStretch->putSamples(samples, nSamples);
    }
    */
#ifndef SOUNDTOUCH_PREVENT_CLICK_AT_RATE_CROSSOVER
    else if (rate <= 1.0f)
    {
        // transpose the rate down, output the transposed sound to tempo changer buffer
        assert(output == pTDStretch);
        pRateTransposer->putSamples(samples, nSamples);
        pTDStretch->moveSamples(*pRateTransposer);
    }
    else
#endif
    {
        // evaluate the tempo changer, then transpose the rate up,
        assert(output == pRateTransposer);
        pTDStretch->putSamples(samples, nSamples);
        pRateTransposer->moveSamples(*pTDStretch);
    }
}


// Validate the configuration that source tracing supports.
void SoundTouch::validateTraceConfiguration() const
{
#ifndef SOUNDTOUCH_FLOAT_SAMPLES
    throw std::invalid_argument(
        "Source tracing requires floating point samples");
#else
    if (bSrateSet == FALSE || channels == 0)
    {
        throw std::invalid_argument(
            "Source tracing requires sample rate and channels to be configured");
    }
    if (channels != 1 && channels != 2 && channels != 6)
    {
        throw std::invalid_argument(
            "Source tracing supports 1, 2 and 6 channels only");
    }
    const uint srate = (uint)pTDStretch->getSettingSampleRate();
    if (srate != 44100 && srate != 48000)
    {
        throw std::invalid_argument(
            "Source tracing supports 44100 and 48000 Hz sample rates only");
    }
    if (!(rate >= 0.5f && rate <= 2.0f) ||
        !(tempo >= 0.5f && tempo <= 2.0f))
    {
        throw std::invalid_argument(
            "Source tracing supports effective rate and tempo in [0.5, 2]");
    }
    // Pitch must stay at the nominal 1.0; the supported matrix is rate/tempo
    // only. The default value is the exact float literal 1.0f.
    if (virtualPitch != 1.0f)
    {
        throw std::invalid_argument(
            "Source tracing supports the default unit pitch only");
    }
    // The default 64-tap AA filter and the default CUBIC interpolator are
    // part of the supported configuration; assert they are in effect.
    if (pRateTransposer->getAAFilter()->getLength() != 64)
    {
        throw std::invalid_argument(
            "Source tracing supports the default 64-tap anti-alias filter");
    }
#endif // SOUNDTOUCH_FLOAT_SAMPLES
}


void SoundTouch::assertTraceNotLocked() const
{
    if (traceActive)
    {
        throw std::logic_error(
            "Stream parameters are fixed while source tracing is active");
    }
}


TracePipe *SoundTouch::finalTracePipe() const
{
    // Mirrors the output pointer chosen in calcEffectiveRateAndTempo(): for
    // rate <= 1 the final stage is TDStretch, otherwise RateTransposer.
    if (rate <= 1.0f)
    {
        return pTDStretch->getTraceOutput();
    }
    return pRateTransposer->getTraceOutput();
}


void SoundTouch::enableSourceTrace(uint64_t firstFrame)
{
    // Only allowed before the first non-empty input after construction/clear.
    if (traceInputSeen)
    {
        throw std::logic_error(
            "Source tracing can only be enabled before non-empty input");
    }

    validateTraceConfiguration();

    traceActive = true;
    traceFirstFrame = firstFrame;
    traceNextFrame = firstFrame;
    traceNumberExhausted = false;

    pTDStretch->setTraceEnabled(TRUE);
    pRateTransposer->setTraceEnabled(TRUE);
}


void SoundTouch::putTracedSamples(const SAMPLETYPE *samples, uint nSamples)
{
    if (nSamples == 0) return;

    // Refuse before writing if the new real frames would exhaust the number
    // space. Padding silence (zeroed buffers handed in by flush) carries no
    // source identity and enters through putTracedSilence(), so every frame
    // reaching here through the public putSamples() is a real input and
    // consumes frame numbers.
    // Assignable numbers are traceNextFrame .. UINT64_MAX, i.e.
    // (max - traceNextFrame + 1) slots; compare without overflow using the
    // (nSamples - 1) form (nSamples == 0 already returned above).
    if (traceNumberExhausted ||
        (uint64_t)nSamples - 1u >
            std::numeric_limits<uint64_t>::max() - traceNextFrame)
    {
        throw std::invalid_argument(
            "Input frame numbering would overflow uint64_t");
    }

    // Build the identity rows for the incoming real frames: a single
    // coefficient of 1 on the frame's own number.
    std::vector<SourceRow> inputRows(nSamples);
    for (uint i = 0; i < nSamples; ++i)
    {
        inputRows[i].push_back(SourceWeight{traceNextFrame, 1.0});
        ++traceNextFrame;
    }
    if (traceNextFrame == 0) traceNumberExhausted = true;
    traceInputSeen = true;

#ifndef SOUNDTOUCH_PREVENT_CLICK_AT_RATE_CROSSOVER
    if (rate <= 1.0f)
    {
        // rate stage first, then tempo stage.
        assert(output == pTDStretch);
        pRateTransposer->processTracedInput(samples, nSamples, inputRows.data());
        pTDStretch->moveTracedFrom(*pRateTransposer->getTraceOutput());
    }
    else
#endif
    {
        // tempo stage first, then rate stage.
        assert(output == pRateTransposer);
        pTDStretch->putTracedSamples(samples, nSamples, inputRows.data());
        pRateTransposer->moveTracedFrom(*pTDStretch->getTraceOutput());
    }
}


void SoundTouch::putTracedSilence(const SAMPLETYPE *samples, uint nSamples)
{
    if (nSamples == 0) return;

    // Empty rows: padding silence has no source identity and consumes no
    // frame numbers.
    std::vector<SourceRow> silentRows(nSamples);

#ifndef SOUNDTOUCH_PREVENT_CLICK_AT_RATE_CROSSOVER
    if (rate <= 1.0f)
    {
        assert(output == pTDStretch);
        pRateTransposer->processTracedInput(samples, nSamples, silentRows.data());
        pTDStretch->moveTracedFrom(*pRateTransposer->getTraceOutput());
    }
    else
#endif
    {
        assert(output == pRateTransposer);
        pTDStretch->putTracedSamples(samples, nSamples, silentRows.data());
        pRateTransposer->moveTracedFrom(*pTDStretch->getTraceOutput());
    }
}


// Flushes the last samples from the processing pipeline to the output.
// Clears also the internal processing buffers.
//
// Note: This function is meant for extracting the last samples of a sound
// stream. This function may introduce additional blank samples in the end
// of the sound stream, and thus it's not recommended to call this function
// in the middle of a sound stream.
void SoundTouch::flush()
{
    int i;
    int nUnprocessed;
    int nOut;
    SAMPLETYPE *buff=(SAMPLETYPE*)alloca(64*channels*sizeof(SAMPLETYPE));

    // check how many samples still await processing, and scale
    // that by tempo & rate to get expected output sample count
    nUnprocessed = numUnprocessedSamples();
    nUnprocessed = (int)((double)nUnprocessed / (tempo * rate) + 0.5);

    nOut = numSamples();        // ready samples currently in buffer ...
    nOut += nUnprocessed;       // ... and how many we expect there to be in the end
    
    memset(buff, 0, 64 * channels * sizeof(SAMPLETYPE));
    // "Push" the last active samples out from the processing pipeline by
    // feeding blank samples into the processing pipeline until new,
    // processed samples appear in the output (not however, more than
    // 8ksamples in any case)
    for (i = 0; i < 128; i ++)
    {
        if (traceActive)
        {
            // Padding silence has no source identity.
            putTracedSilence(buff, 64);
        }
        else
        {
            putSamples(buff, 64);
        }
        if ((int)numSamples() >= nOut)
        {
            // Enough new samples have appeared into the output!
            // As samples come from processing with bigger chunks, now truncate it
            // back to maximum "nOut" samples to improve duration accuracy
            adjustAmountOfSamples(nOut);

            // finish
            break;
        }
    }

    // Clear working buffers
    pRateTransposer->clear();
    pTDStretch->clearInput();
    // yet leave the 'tempoChanger' output intouched as that's where the
    // flushed samples are!
}


// Changes a setting controlling the processing system behaviour. See the
// 'SETTING_...' defines for available setting ID's.
BOOL SoundTouch::setSetting(int settingId, int value)
{
    int sampleRate, sequenceMs, seekWindowMs, overlapMs;

    // While tracing, AA filter and quickseek (along with all other stream
    // parameters) are fixed. Read-only nominal settings never change state.
    if (traceActive && settingId != SETTING_NOMINAL_INPUT_SEQUENCE &&
        settingId != SETTING_NOMINAL_OUTPUT_SEQUENCE)
    {
        assertTraceNotLocked();
    }

    // read current tdstretch routine parameters
    pTDStretch->getParameters(&sampleRate, &sequenceMs, &seekWindowMs, &overlapMs);

    switch (settingId) 
    {
        case SETTING_USE_AA_FILTER :
            // enables / disabless anti-alias filter
            pRateTransposer->enableAAFilter((value != 0) ? TRUE : FALSE);
            return TRUE;

        case SETTING_AA_FILTER_LENGTH :
            // sets anti-alias filter length
            pRateTransposer->getAAFilter()->setLength(value);
            return TRUE;

        case SETTING_USE_QUICKSEEK :
            // enables / disables tempo routine quick seeking algorithm
            pTDStretch->enableQuickSeek((value != 0) ? TRUE : FALSE);
            return TRUE;

        case SETTING_SEQUENCE_MS:
            // change time-stretch sequence duration parameter
            pTDStretch->setParameters(sampleRate, value, seekWindowMs, overlapMs);
            return TRUE;

        case SETTING_SEEKWINDOW_MS:
            // change time-stretch seek window length parameter
            pTDStretch->setParameters(sampleRate, sequenceMs, value, overlapMs);
            return TRUE;

        case SETTING_OVERLAP_MS:
            // change time-stretch overlap length parameter
            pTDStretch->setParameters(sampleRate, sequenceMs, seekWindowMs, value);
            return TRUE;

        default :
            return FALSE;
    }
}


// Reads a setting controlling the processing system behaviour. See the
// 'SETTING_...' defines for available setting ID's.
//
// Returns the setting value.
int SoundTouch::getSetting(int settingId) const
{
    int temp;

    switch (settingId) 
    {
        case SETTING_USE_AA_FILTER :
            return (uint)pRateTransposer->isAAFilterEnabled();

        case SETTING_AA_FILTER_LENGTH :
            return pRateTransposer->getAAFilter()->getLength();

        case SETTING_USE_QUICKSEEK :
            return (uint)   pTDStretch->isQuickSeekEnabled();

        case SETTING_SEQUENCE_MS:
            pTDStretch->getParameters(NULL, &temp, NULL, NULL);
            return temp;

        case SETTING_SEEKWINDOW_MS:
            pTDStretch->getParameters(NULL, NULL, &temp, NULL);
            return temp;

        case SETTING_OVERLAP_MS:
            pTDStretch->getParameters(NULL, NULL, NULL, &temp);
            return temp;

		case SETTING_NOMINAL_INPUT_SEQUENCE :
			return pTDStretch->getInputSampleReq();

		case SETTING_NOMINAL_OUTPUT_SEQUENCE :
			return pTDStretch->getOutputBatchSize();

		default :
            return 0;
    }
}


// Clears all the samples in the object's output and internal processing
// buffers.
void SoundTouch::clear()
{
    pRateTransposer->clear();
    pTDStretch->clear();

    // clear() ends source tracing and drops all traced history.
    pTDStretch->setTraceEnabled(FALSE);
    pRateTransposer->setTraceEnabled(FALSE);
    traceActive = false;
    traceInputSeen = false;
    traceNumberExhausted = false;
    traceNextFrame = traceFirstFrame;
}


// Traced read: PCM and the matching source rows are delivered together.
uint SoundTouch::receiveSamples(SAMPLETYPE *pcm, uint capacity,
                                std::vector<SourceRow> &rows)
{
    if (!traceActive)
    {
        throw std::logic_error(
            "Source tracing is not enabled; use the legacy receiveSamples overload");
    }

    rows.clear();
    TracePipe *pipe = finalTracePipe();
    uint n = pipe->receiveSamples(pcm, capacity, &rows);
    return n;
}


// Legacy copying read. While tracing, the matching rows are discarded in
// lock-step so a later traced read cannot get misaligned.
uint SoundTouch::receiveSamples(SAMPLETYPE *output, uint maxSamples)
{
    if (!traceActive)
    {
        return FIFOProcessor::receiveSamples(output, maxSamples);
    }
    return finalTracePipe()->receiveSamples(output, maxSamples, nullptr);
}


// Legacy discard-only read, kept aligned with the row storage while tracing.
uint SoundTouch::receiveSamples(uint maxSamples)
{
    if (!traceActive)
    {
        return FIFOProcessor::receiveSamples(maxSamples);
    }
    return finalTracePipe()->receiveSamples(maxSamples);
}


// Output trimming; rows are trimmed together with the PCM while tracing.
uint SoundTouch::adjustAmountOfSamples(uint numSamples)
{
    if (!traceActive)
    {
        return FIFOProcessor::adjustAmountOfSamples(numSamples);
    }
    return finalTracePipe()->adjustAmountOfSamples(numSamples);
}


size_t SoundTouch::getTraceStorageTerms() const
{
    if (!traceActive) return 0;
    return pTDStretch->getTraceStorageTerms() +
           pRateTransposer->getTraceStorageTerms();
}



/// Returns number of samples currently unprocessed.
uint SoundTouch::numUnprocessedSamples() const
{
    FIFOSamplePipe * psp;
    if (pTDStretch)
    {
        psp = pTDStretch->getInput();
        if (psp)
        {
            return psp->numSamples();
        }
    }
    return 0;
}
