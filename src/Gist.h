//=======================================================================
/** @file Gist.h
 *  @brief Includes all relevant parts of the 'Gist' audio analysis library
 *  @author Adam Stark
 *  @copyright Copyright (C) 2013  Adam Stark
 *
 * This file is part of the 'Gist' audio analysis library
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
//=======================================================================

#ifndef __GISTHEADER__
#define __GISTHEADER__

//=======================================================================
// core
#include "CoreTimeDomainFeatures.h"
#include "CoreFrequencyDomainFeatures.h"

// onset detection functions
#include "OnsetDetectionFunction.h"

// pitch detection
#include "Yin.h"

// MFCC
#include "MFCC.h"

//=======================================================================
// fft
#ifdef USE_FFTW
#include "fftw3.h"
#endif

#ifdef USE_KISS_FFT
#include "kiss_fft.h"
#endif

#ifdef USE_ACCELERATE_FFT
#include "AccelerateFFT.h"
#endif

#if !(defined(USE_FFTW) ^ defined(USE_KISS_FFT) ^ defined (USE_ACCELERATE_FFT))
#error "You must define one FFT macro to ensure you select a FFT implementation - either USE_FFTW, USE_KISS_FFT or USE_ACCELERATE_FFT. You have either not defined one of these macros or you have defined more than one of them."
#endif

#include "WindowFunctions.h"

#include <memory>

//=======================================================================
/** Class for all performing all Gist audio analyses */
template <class T>
class Gist
{
public:
    
    //=======================================================================
    /** Constructor
     * @param audioFrameSize the input audio frame size
     * @param fs the input audio sample rate
     * @param windowType the type of window function to use
     */
    Gist (int audioFrameSize, int fs, WindowType windowType = HanningWindow);

    /** Destructor */
    ~Gist();

    //=======================================================================
    /** Set the audio frame size.
     * @param frameSize_ the frame size to use
     */
    void setAudioFrameSize (int audioFrameSize);

    /** Set the sampling frequency of input audio 
     * @param fs the sampling frequency 
     */
    void setSamplingFrequency (int fs);
    
    //=======================================================================
    /** @Returns the audio frame size currently being used */
    int getAudioFrameSize();
    
    /** @Returns the audio sampling frequency being used for analysis */
    int getSamplingFrequency();

    //=======================================================================
    /** Process an audio frame
     * @param audioFrame a vector containing audio samples
     */
    void processAudioFrame (const std::vector<T>& audioFrame);

    /** Process an audio frame
     * @param frame a pointer to an array containing the audio frame
     * @param numSamples the number of samples in the audio frame
     */
    void processAudioFrame (const T* frame, int numSamples);

    /** Gist automatically calculates the magnitude spectrum when processAudioFrame() is called, this function returns it.
     @returns the current magnitude spectrum */
    const std::vector<T>& getMagnitudeSpectrum();

    //================= CORE TIME DOMAIN FEATURES =================

    /** @Returns the root mean square (RMS) of the currently stored audio frame */
    T rootMeanSquare();

    /** @Returns the peak energy of the currently stored audio frame */
    T peakEnergy();

    /** @Returns the zero crossing rate of the currently stored audio frame */
    T zeroCrossingRate();

    //=============== CORE FREQUENCY DOMAIN FEATURES ==============

    /** @Returns the spectral centroid from the magnitude spectrum */
    T spectralCentroid();

    /** @Returns the spectral crest */
    T spectralCrest();

    /** @Returns the spectral flatness of the magnitude spectrum */
    T spectralFlatness();
    
    /** @Returns the spectral rolloff of the magnitude spectrum */
    T spectralRolloff();
    
    /** @Returns the spectral kurtosis of the magnitude spectrum */
    T spectralKurtosis();

    //================= ONSET DETECTION FUNCTIONS =================

    /** @Returns the energy difference onset detection function sample for the magnitude spectrum frame */
    T energyDifference();

    /** @Returns the spectral difference onset detection function sample for the magnitude spectrum frame */
    T spectralDifference();

    /** @Returns the half wave rectified complex spectral difference onset detection function sample for the magnitude spectrum frame */
    T spectralDifferenceHWR();

    /** @Returns the complex spectral difference onset detection function sample for the magnitude spectrum frame */
    T complexSpectralDifference();

    /** @Returns the high frequency content onset detection function sample for the magnitude spectrum frame */
    T highFrequencyContent();

    //=========================== PITCH ============================

    /** @Returns a monophonic pitch estimate according to the Yin algorithm */
    T pitch();

    //=========================== MFCCs =============================
    
    /** Calculates the Mel Frequency Spectrum */
    const std::vector<T>& getMelFrequencySpectrum();

    /** Calculates the Mel-frequency Cepstral Coefficients */
    const std::vector<T>& getMelFrequencyCepstralCoefficients();

    //==================== TRANSIENT TIMELINE =====================

    /** One analysed window on the streaming transient timeline.
     *  The point keeps its complex spectral difference score whether or not
     *  the transient marker conditions are satisfied. */
    struct TransientPoint
    {
        long long sourceSample; /**< absolute source sample index of the window centre */
        T score;                /**< complex spectral difference score of the window */
        bool isTransient;       /**< true once the marker conditions have been confirmed */
    };

    /** Configure the streaming audio entry point. Must be called before
     *  processAudioBlock(). Resets any streaming state and results.
     * @param hopSize_ number of source samples between successive analysis windows
     * @param transientThreshold_ score a window must exceed (strictly) to be a marker
     */
    void configureTransientTimeline (int hopSize_, T transientThreshold_);

    /** Feed a block of PCM samples together with the absolute source sample
     *  index of its first sample. Blocks that do not continue the previous
     *  block sample-for-sample start a new segment: pending windows and any
     *  unconfirmed transient candidate are discarded so that phase is never
     *  compared across the recording gap. Analysis only advances here.
     * @param blockStartSample absolute source sample index of the first sample
     * @param samples the PCM samples in the block
     */
    void processAudioBlock (long long blockStartSample, const std::vector<T>& samples);

    /** Feed a block of PCM samples from a raw array. @see processAudioBlock */
    void processAudioBlock (long long blockStartSample, const T* samples, int numSamples);

    /** @returns every window analysed so far, in source order, with scores and
     *  marker flags. Reading it never advances the analysis. */
    const std::vector<TransientPoint>& getTransientTimeline() const;

    /** @returns the confirmed transient markers, in source order. A window is
     *  only confirmed once the window to its right has been analysed, so a
     *  candidate left at the end of a stream is never returned. */
    std::vector<TransientPoint> getTransientMarkers() const;

    /** @returns the number of contiguous segments seen since the last reset */
    int getTransientSegmentCount() const;

    /** Clear all streaming buffers, phase history and computed results. The
     *  configured hop size and threshold are kept. */
    void resetTransientTimeline();

private:
    //=======================================================================

    /** Configure the FFT implementation given the audio frame size) */
    void configureFFT();

    /** Free all FFT-related data */
    void freeFFT();

    /** perform the FFT on the current audio frame */
    void performFFT();

    //=======================================================================

#ifdef USE_FFTW
    fftw_plan p;          /**< fftw plan */
    fftw_complex* fftIn;  /**< to hold complex fft values for input */
    fftw_complex* fftOut; /**< to hold complex fft values for output */
#endif

#ifdef USE_KISS_FFT
    kiss_fft_cfg cfg;     /**< Kiss FFT configuration */
    kiss_fft_cpx* fftIn;  /**< FFT input samples, in complex form */
    kiss_fft_cpx* fftOut; /**< FFT output samples, in complex form */
#endif
    
#ifdef USE_ACCELERATE_FFT
    AccelerateFFT<T> accelerateFFT;
#endif

    int frameSize;                    /**< The audio frame size */
    int samplingFrequency;            /**< The sampling frequency used for analysis */
    WindowType windowType;            /**< The window type used in FFT analysis */

    std::vector<T> audioFrame;        /**< The current audio frame */
    std::vector<T> windowFunction;    /**< The window function used in FFT processing */
    std::vector<T> fftReal;           /**< The real part of the FFT for the current audio frame */
    std::vector<T> fftImag;           /**< The imaginary part of the FFT for the current audio frame */
    std::vector<T> magnitudeSpectrum; /**< The magnitude spectrum of the current audio frame */

    bool fftConfigured;

    /** object to compute core time domain features */
    CoreTimeDomainFeatures<T> coreTimeDomainFeatures;

    /** object to compute core frequency domain features */
    CoreFrequencyDomainFeatures<T> coreFrequencyDomainFeatures;

    /** object to compute onset detection functions */
    OnsetDetectionFunction<T> onsetDetectionFunction;

    /** object to compute pitch estimates via the Yin algorithm */
    Yin<T> yin;

    /** object to compute MFCCs and mel-frequency specta */
    MFCC<T> mfcc;

    //=============== transient streaming timeline ===============

    /** streaming analysis state, defined in TransientTimeline.cpp.
     *  shared_ptr owns it through a type-erased deleter, so the frame-based
     *  Gist code never needs the complete state type */
    struct TransientTimelineState;
    std::shared_ptr<TransientTimelineState> transientState = nullptr;

    /** lazily create the streaming state the first time a streaming API
     *  is used; defined in TransientTimeline.cpp */
    TransientTimelineState& ensureTransientState();
};

#endif
