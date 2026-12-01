/*############################################################################*/
/*#                                                                          #*/
/*#  Ambisonic C++ Library                                                   #*/
/*#  InputTimeConvolver - partitioned FFT convolution with time-tagged       #*/
/*#  filter bank changes.                                                    #*/
/*#                                                                          #*/
/*#  Each input sample keeps the response that was bound to it when it was   #*/
/*#  fed in: samples emitted before a filter switch keep convolving with the #*/
/*#  old bank (including its full tail), samples emitted afterwards use the  #*/
/*#  new bank, and an optional linear cross-fade blends the two banks on the #*/
/*#  input samples of the transition region.                                  #*/
/*#                                                                          #*/
/*#  Filename:      InputTimeConvolver.h                                     #*/
/*#  Licence:       LGPL                                                     #*/
/*#                                                                          #*/
/*############################################################################*/

#ifndef SPATIALAUDIO_INPUT_TIME_CONVOLVER_H
#define SPATIALAUDIO_INPUT_TIME_CONVOLVER_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "SpatialaudioAPI.h"
#include "kiss_fft/kiss_fft.h"
#include "kiss_fft/kiss_fftr.h"

namespace spaudio {

    /// A filter bank: 2*C coefficient vectors, left ear channels first then
    /// right ear channels. An empty vector is a silent kernel.
    using FilterBank = std::vector<std::vector<float>>;

    /** Uniformly partitioned (2B-point FFT) overlap-add convolver whose
     *  filter banks can be switched at absolute input sample positions.
     *
     *  Every B-frame input block is analysed once (plus the strictly needed
     *  weighted analyses during a fade) and its spectra are tagged with the
     *  bank slots they were bound to. Delayed filter partitions therefore
     *  always pair with the response an input block actually carried. The
     *  convolver owns a fixed pool of eight reusable bank slots, and all
     *  working memory is allocated at configuration time: Process() and
     *  DrainInputTime() never touch the heap. */
    class SPAUDIO_API InputTimeConvolver
    {
    public:
        static const unsigned kSlotCount = 8;
        static const unsigned char kInvalidSlot = 0xFF;

        InputTimeConvolver();
        ~InputTimeConvolver();

        InputTimeConvolver(const InputTimeConvolver&) = delete;
        InputTimeConvolver& operator=(const InputTimeConvolver&) = delete;

        /** Configure the convolver.
         *
         * @param order     Ambisonic order, 1..3. Channel count C = (order+1)^2.
         * @param partition Partition size B, a power of two in [32, 512].
         *                  FFT size is fixed to 2B and the latency is B frames.
         * @param maxTaps   Maximum kernel length K, in [1, 8192].
         * @param initial   Initial bank H0: exactly 2*C vectors, each of length
         *                  at most K (missing taps are zero padded).
         * @return          true on success; on failure the object is unchanged.
         */
        bool ConfigureInputTime(unsigned order,
            unsigned partition,
            unsigned maxTaps,
            const FilterBank& initial);

        /** Queue a bank switch at absolute input position @p at.
         *
         * Events must be queued strictly between processing calls, with @p at
         * strictly increasing and at least 2B apart, and not before the number
         * of already submitted input frames. @p fade (0..B) linearly blends
         * the previous bank into @p filters over the first Fade input samples.
         * Coefficients are copied; the caller may release @p filters afterwards.
         */
        bool QueueInputTime(std::uint64_t at, unsigned fade, const FilterBank& filters);

        /** Fixed algorithmic latency in frames (always B when configured). */
        unsigned InputTimeLatency() const;

        /** Push @p nSamples frames of C-channel input and produce the same
         *  number of stereo output frames. nSamples must be in [0, B]; a zero
         *  length call is a no-op and may use null pointers.
         *  Returns false when the stream has already been ended by Drain(). */
        bool Process(const float* const* input, float** output, unsigned nSamples);

        /** End the input stream and flush the B-frame delay together with the
         *  filter tails. After the first effective call only draining is
         *  possible. Copies up to @p capacity stereo frames into @p output;
         *  capacity 0 is a no-op. Returns the number of frames copied. */
        std::size_t DrainInputTime(float** output, std::size_t capacity);

        /** Clear all input, output and queued events, return to the initial
         *  bank at input index 0 with the B-frame delay re-armed. */
        void Reset();

        bool IsConfigured() const { return m_bConfigured; }
        unsigned GetOrder() const { return m_nOrder; }
        unsigned GetChannelCount() const { return m_nChannels; }
        unsigned GetPartition() const { return m_nBlockSize; }
        unsigned GetMaxTaps() const { return m_nMaxTaps; }

    private:
        struct Event
        {
            std::uint64_t at;  // absolute input index of the switch
            unsigned fade;     // 0..B
            unsigned slot;     // target bank slot
            unsigned prevSlot; // bank slot active immediately before this event
        };

        struct Slot
        {
            // P filter partitions * 2C channels * fftBins complex samples.
            std::vector<kiss_fft_cpx> spectrum;
            bool used = false;
            bool silent = false;
        };

        bool validateBank(const FilterBank& bank) const;
        bool loadSlot(unsigned slot, const FilterBank& bank);
        void releaseStaleSlots();
        void runBlock(const float* const* input);
        void buildBlockRecord(unsigned blockIndex, const float* const* input);
        std::size_t popOutput(float** output, std::size_t count);
        void clearTransientState();

        bool m_bConfigured = false;
        bool m_bEnded = false;

        unsigned m_nOrder = 0;
        unsigned m_nChannels = 0;
        unsigned m_nBlockSize = 0;     // B
        unsigned m_nFftSize = 0;       // 2B
        unsigned m_nFftBins = 0;       // B + 1
        unsigned m_nMaxTaps = 0;       // K
        unsigned m_nPartitions = 0;    // P = ceil(K/B)
        float m_fFftScaler = 0.f;

        kiss_fftr_cfg m_pFftCfg = nullptr;
        kiss_fftr_cfg m_pIFftCfg = nullptr;

        Slot m_slots[kSlotCount];
        unsigned m_nInitialSlot = 0;
        FilterBank m_initialBank;

        // Pending events, ordered by at. The live count is bounded by the slot
        // pool (each event owns a slot until its tail has retired).
        Event m_events[kSlotCount];
        unsigned m_nEventCount = 0;
        unsigned m_nCurrentSlot = 0; // slot bound to the most recent samples
        // Absolute position of the most recently accepted event, including
        // ones already pruned from m_events; sentinel when none was queued.
        std::uint64_t m_nLastEventAt = UINT64_MAX;

        // Input block spectrum ring: P records, each with up to two tagged
        // analyses (A always, B only inside a fade block) per channel.
        std::vector<kiss_fft_cpx> m_vRecordSpectra; // P * 2 * C * bins
        std::vector<unsigned char> m_vTagA;         // P * C
        std::vector<unsigned char> m_vTagB;         // P * C

        std::vector<float> m_vFftIn;       // 2B, zero-padded block builder
        std::vector<float> m_vStaging;     // C*B, sub-block input accumulation
        std::vector<float> m_vWeights;     // 2B: old weights then new weights
        std::vector<kiss_fft_cpx> m_vAccum; // 2 * bins, per-ear frequency sum
        std::vector<float> m_vTime;        // 2B, IFFT output
        std::vector<float> m_vOverlap;     // 2 * B overlap-add state
        std::vector<float> m_vOutRing;     // stereo output ring

        std::uint64_t m_nCommitted = 0;    // real input frames submitted
        unsigned m_nBlockFill = 0;         // samples accumulated for next block
        std::uint64_t m_nBlockCounter = 0; // number of blocks emitted
        std::size_t m_nOutRead = 0;
        std::size_t m_nOutWrite = 0;
        std::size_t m_nOutLevel = 0;
        std::uint64_t m_nDelivered = 0;    // frames already handed to callers

        bool m_bDrainStarted = false;
        unsigned m_nDrainBlocksDone = 0;
        unsigned m_nDrainBlocksTotal = 0;
    };

} // namespace spaudio

#endif // SPATIALAUDIO_INPUT_TIME_CONVOLVER_H
