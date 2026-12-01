/*############################################################################*/
/*#                                                                          #*/
/*#  Ambisonic C++ Library                                                   #*/
/*#  InputTimeConvolver - partitioned FFT convolution with time-tagged       #*/
/*#  filter bank changes.                                                    #*/
/*#                                                                          #*/
/*#  Filename:      InputTimeConvolver.cpp                                   #*/
/*#  Licence:       LGPL                                                     #*/
/*#                                                                          #*/
/*############################################################################*/

#include "InputTimeConvolver.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace spaudio {

    const unsigned char InputTimeConvolver::kInvalidSlot;

    namespace {
        bool isPowerOfTwo(unsigned v)
        {
            return v != 0 && (v & (v - 1)) == 0;
        }
    }

    InputTimeConvolver::InputTimeConvolver() = default;

    InputTimeConvolver::~InputTimeConvolver()
    {
        if (m_pFftCfg != nullptr)
            kiss_fftr_free(m_pFftCfg);
        if (m_pIFftCfg != nullptr)
            kiss_fftr_free(m_pIFftCfg);
    }

    bool InputTimeConvolver::validateBank(const FilterBank& bank) const
    {
        if (!m_bConfigured)
            return false;
        if (bank.size() != static_cast<std::size_t>(2) * m_nChannels)
            return false;
        for (const std::vector<float>& kernel : bank)
        {
            if (kernel.size() > m_nMaxTaps)
                return false;
            for (float v : kernel)
            {
                if (!std::isfinite(v))
                    return false;
            }
        }
        return true;
    }

    bool InputTimeConvolver::loadSlot(unsigned slot, const FilterBank& bank)
    {
        Slot& s = m_slots[slot];
        std::fill(s.spectrum.begin(), s.spectrum.end(), kiss_fft_cpx{ 0.f, 0.f });
        s.silent = true;
        const std::size_t kernels = static_cast<std::size_t>(2) * m_nChannels;
        for (std::size_t kernel = 0; kernel < kernels; ++kernel)
        {
            const std::vector<float>& taps = bank[kernel];
            for (unsigned p = 0; p < m_nPartitions; ++p)
            {
                std::fill(m_vFftIn.begin(), m_vFftIn.end(), 0.f);
                const unsigned offset = p * m_nBlockSize;
                if (offset < taps.size())
                {
                    const unsigned count = static_cast<unsigned>(
                        std::min<std::size_t>(m_nBlockSize, taps.size() - offset));
                    if (count > 0)
                        s.silent = false;
                    std::memcpy(m_vFftIn.data(), taps.data() + offset,
                        count * sizeof(float));
                }
                kiss_fft_cpx* dst = s.spectrum.data()
                    + (static_cast<std::size_t>(p) * kernels + kernel) * m_nFftBins;
                kiss_fftr(m_pFftCfg, m_vFftIn.data(), dst);
            }
        }
        s.used = true;
        return true;
    }

    bool InputTimeConvolver::ConfigureInputTime(unsigned order,
        unsigned partition,
        unsigned maxTaps,
        const FilterBank& initial)
    {
        if (order < 1 || order > 3)
            return false;
        if (!isPowerOfTwo(partition) || partition < 32 || partition > 512)
            return false;
        if (maxTaps < 1 || maxTaps > 8192)
            return false;

        const unsigned channels = (order + 1) * (order + 1);
        if (initial.size() != static_cast<std::size_t>(2) * channels)
            return false;
        for (const std::vector<float>& kernel : initial)
        {
            if (kernel.size() > maxTaps)
                return false;
            for (float v : kernel)
            {
                if (!std::isfinite(v))
                    return false;
            }
        }

        // All checks above are non-destructive. Allocate the new FFT configs
        // before touching any existing state so an allocation failure leaves a
        // previously configured object intact.
        kiss_fftr_cfg newFft = kiss_fftr_alloc(
            static_cast<int>(2 * partition), 0, nullptr, nullptr);
        kiss_fftr_cfg newIFft = kiss_fftr_alloc(
            static_cast<int>(2 * partition), 1, nullptr, nullptr);
        if (newFft == nullptr || newIFft == nullptr)
        {
            if (newFft != nullptr)
                kiss_fftr_free(newFft);
            if (newIFft != nullptr)
                kiss_fftr_free(newIFft);
            return false;
        }
        if (m_pFftCfg != nullptr)
            kiss_fftr_free(m_pFftCfg);
        if (m_pIFftCfg != nullptr)
            kiss_fftr_free(m_pIFftCfg);
        m_pFftCfg = newFft;
        m_pIFftCfg = newIFft;

        m_nOrder = order;
        m_nChannels = channels;
        m_nBlockSize = partition;
        m_nFftSize = 2 * partition;
        m_nFftBins = partition + 1;
        m_nMaxTaps = maxTaps;
        m_nPartitions = (maxTaps + partition - 1) / partition;
        m_fFftScaler = 1.f / static_cast<float>(m_nFftSize);

        const std::size_t kernels = static_cast<std::size_t>(2) * channels;
        const std::size_t bins = m_nFftBins;

        for (Slot& slot : m_slots)
        {
            slot.used = false;
            slot.silent = false;
            slot.spectrum.assign(
                static_cast<std::size_t>(m_nPartitions) * kernels * bins,
                kiss_fft_cpx{ 0.f, 0.f });
        }

        m_initialBank = initial;
        m_nInitialSlot = 0;

        const std::size_t recordSpectra =
            static_cast<std::size_t>(m_nPartitions) * 2 * channels * bins;
        m_vRecordSpectra.assign(recordSpectra, kiss_fft_cpx{ 0.f, 0.f });
        m_vTagA.assign(static_cast<std::size_t>(m_nPartitions) * channels, kInvalidSlot);
        m_vTagB.assign(static_cast<std::size_t>(m_nPartitions) * channels, kInvalidSlot);

        m_vFftIn.assign(m_nFftSize, 0.f);
        m_vStaging.assign(static_cast<std::size_t>(channels) * partition, 0.f);
        m_vWeights.assign(static_cast<std::size_t>(2) * partition, 0.f);
        m_vAccum.assign(static_cast<std::size_t>(2) * bins, kiss_fft_cpx{ 0.f, 0.f });
        m_vTime.assign(m_nFftSize, 0.f);
        m_vOverlap.assign(static_cast<std::size_t>(2) * partition, 0.f);

        // The ring must absorb the B-frame prefilling plus every tail block
        // that could be left buffered behind a sequence of capacity-1 drains.
        const std::size_t ringFrames =
            static_cast<std::size_t>(m_nPartitions + 3) * partition;
        m_vOutRing.assign(ringFrames * 2, 0.f);

        m_bConfigured = true;
        loadSlot(m_nInitialSlot, m_initialBank);
        clearTransientState();
        return true;
    }

    void InputTimeConvolver::clearTransientState()
    {
        m_bEnded = false;
        m_bDrainStarted = false;
        m_nCommitted = 0;
        m_nBlockFill = 0;
        m_nBlockCounter = 0;
        m_nEventCount = 0;
        m_nCurrentSlot = m_nInitialSlot;
        m_nLastEventAt = UINT64_MAX;
        m_nDrainBlocksDone = 0;
        m_nDrainBlocksTotal = 0;
        m_nDelivered = 0;

        std::fill(m_vStaging.begin(), m_vStaging.end(), 0.f);
        std::fill(m_vRecordSpectra.begin(), m_vRecordSpectra.end(),
            kiss_fft_cpx{ 0.f, 0.f });
        std::fill(m_vTagA.begin(), m_vTagA.end(), kInvalidSlot);
        std::fill(m_vTagB.begin(), m_vTagB.end(), kInvalidSlot);
        std::fill(m_vOverlap.begin(), m_vOverlap.end(), 0.f);
        std::fill(m_vOutRing.begin(), m_vOutRing.end(), 0.f);

        // The first B output frames are the (silent) prefilled delay line.
        m_nOutRead = 0;
        m_nOutWrite = m_nBlockSize;
        m_nOutLevel = m_nBlockSize;

        for (unsigned i = 0; i < kSlotCount; ++i)
        {
            if (i != m_nInitialSlot)
                m_slots[i].used = false;
        }
    }

    void InputTimeConvolver::Reset()
    {
        if (!m_bConfigured)
            return;
        loadSlot(m_nInitialSlot, m_initialBank);
        clearTransientState();
    }

    void InputTimeConvolver::releaseStaleSlots()
    {
        bool needed[kSlotCount] = {};
        // The bank bound to the newest samples keeps its slot until the event
        // that replaces it has been processed.
        needed[m_nCurrentSlot] = true;

        for (unsigned i = 0; i < m_nEventCount; ++i)
            needed[m_events[i].slot] = true;

        const std::size_t tagCount =
            static_cast<std::size_t>(m_nPartitions) * m_nChannels;
        for (std::size_t i = 0; i < tagCount; ++i)
        {
            if (m_vTagA[i] != kInvalidSlot)
                needed[m_vTagA[i]] = true;
            if (m_vTagB[i] != kInvalidSlot)
                needed[m_vTagB[i]] = true;
        }

        for (unsigned i = 0; i < kSlotCount; ++i)
        {
            if (m_slots[i].used && !needed[i])
                m_slots[i].used = false;
        }
    }

    bool InputTimeConvolver::QueueInputTime(std::uint64_t at,
        unsigned fade,
        const FilterBank& filters)
    {
        if (!m_bConfigured || m_bEnded)
            return false;
        if (fade > m_nBlockSize)
            return false;
        if (!validateBank(filters))
            return false;
        if (at < m_nCommitted)
            return false;
        // Compare against the last accepted event even if it has already
        // been pruned from the active list.
        if (m_nLastEventAt != UINT64_MAX &&
            (at <= m_nLastEventAt ||
                at < m_nLastEventAt + static_cast<std::uint64_t>(2) * m_nBlockSize))
            return false;

        // Reclaim slots whose tails have fully retired before looking for room.
        releaseStaleSlots();
        int freeSlot = -1;
        for (unsigned i = 0; i < kSlotCount; ++i)
        {
            if (!m_slots[i].used)
            {
                freeSlot = static_cast<int>(i);
                break;
            }
        }
        if (freeSlot < 0)
            return false;

        loadSlot(static_cast<unsigned>(freeSlot), filters);
        const unsigned predecessor = m_nEventCount == 0
            ? m_nCurrentSlot
            : m_events[m_nEventCount - 1].slot;
        m_events[m_nEventCount++] =
            Event{ at, fade, static_cast<unsigned>(freeSlot), predecessor };
        m_nLastEventAt = at;
        return true;
    }

    unsigned InputTimeConvolver::InputTimeLatency() const
    {
        return m_bConfigured ? m_nBlockSize : 0;
    }

    void InputTimeConvolver::buildBlockRecord(unsigned blockIndex,
        const float* const* input)
    {
        const std::size_t bins = m_nFftBins;
        const std::uint64_t blockStart =
            static_cast<std::uint64_t>(blockIndex) * m_nBlockSize;
        const std::uint64_t blockEnd = blockStart + m_nBlockSize;
        const unsigned record = blockIndex % m_nPartitions;

        // Slot bound to the first sample of the block if no fade overlaps.
        unsigned slotCurrent = m_nCurrentSlot;
        for (unsigned i = 0; i < m_nEventCount; ++i)
        {
            if (m_events[i].at <= blockStart)
                slotCurrent = m_events[i].slot;
        }

        int overlapEvent = -1;
        for (unsigned i = 0; i < m_nEventCount; ++i)
        {
            const Event& ev = m_events[i];
            if (ev.at < blockEnd &&
                ev.at + static_cast<std::uint64_t>(ev.fade) > blockStart)
            {
                overlapEvent = static_cast<int>(i);
                break;
            }
        }

        unsigned slotOld = slotCurrent;
        unsigned slotNew = kInvalidSlot;
        bool needOld = true;
        bool needNew = false;
        float* wOld = m_vWeights.data();
        float* wNew = m_vWeights.data() + m_nBlockSize;

        if (overlapEvent >= 0)
        {
            const Event& ev = m_events[overlapEvent];
            slotOld = ev.prevSlot;
            slotNew = ev.slot;
            needOld = false;
            needNew = false;
            for (unsigned j = 0; j < m_nBlockSize; ++j)
            {
                const std::uint64_t k = blockStart + j;
                float oldWeight = 1.f;
                float newWeight = 0.f;
                if (k >= ev.at)
                {
                    if (ev.fade > 0 && k < ev.at + ev.fade)
                    {
                        const float alpha =
                            static_cast<float>(k - ev.at + 1) / static_cast<float>(ev.fade);
                        oldWeight = 1.f - alpha;
                        newWeight = alpha;
                    }
                    else
                    {
                        oldWeight = 0.f;
                        newWeight = 1.f;
                    }
                }
                wOld[j] = oldWeight;
                wNew[j] = newWeight;
                needOld = needOld || (oldWeight != 0.f);
                needNew = needNew || (newWeight != 0.f);
            }
        }
        else
        {
            std::fill(wOld, wOld + m_nBlockSize, 1.f);
            std::fill(wNew, wNew + m_nBlockSize, 0.f);
        }

        for (unsigned c = 0; c < m_nChannels; ++c)
        {
            const std::size_t tagIndex =
                static_cast<std::size_t>(record) * m_nChannels + c;
            kiss_fft_cpx* specA = m_vRecordSpectra.data()
                + ((static_cast<std::size_t>(record) * 2 + 0) * m_nChannels + c) * bins;
            kiss_fft_cpx* specB = m_vRecordSpectra.data()
                + ((static_cast<std::size_t>(record) * 2 + 1) * m_nChannels + c) * bins;
            std::fill(specA, specA + bins, kiss_fft_cpx{ 0.f, 0.f });
            std::fill(specB, specB + bins, kiss_fft_cpx{ 0.f, 0.f });
            m_vTagA[tagIndex] = kInvalidSlot;
            m_vTagB[tagIndex] = kInvalidSlot;

            // Zero padding (drain): silent spectra, no slots are referenced.
            if (input == nullptr)
                continue;

            const float* channel = input[c];
            if (needOld)
            {
                for (unsigned j = 0; j < m_nBlockSize; ++j)
                    m_vFftIn[j] = channel[j] * wOld[j];
                std::fill(m_vFftIn.begin() + m_nBlockSize, m_vFftIn.end(), 0.f);
                kiss_fftr(m_pFftCfg, m_vFftIn.data(), specA);
                m_vTagA[tagIndex] = static_cast<unsigned char>(slotOld);
            }
            if (needNew)
            {
                for (unsigned j = 0; j < m_nBlockSize; ++j)
                    m_vFftIn[j] = channel[j] * wNew[j];
                std::fill(m_vFftIn.begin() + m_nBlockSize, m_vFftIn.end(), 0.f);
                kiss_fftr(m_pFftCfg, m_vFftIn.data(), specB);
                m_vTagB[tagIndex] = static_cast<unsigned char>(slotNew);
            }
        }

        // Promote the current bank and drop events whose transition region is
        // fully behind this block. Slots stay live via the block record tags.
        for (unsigned i = 0; i < m_nEventCount; ++i)
        {
            if (m_events[i].at <= blockEnd)
                m_nCurrentSlot = m_events[i].slot;
        }
        unsigned kept = 0;
        for (unsigned i = 0; i < m_nEventCount; ++i)
        {
            const Event& ev = m_events[i];
            if (ev.at + static_cast<std::uint64_t>(ev.fade) > blockEnd)
                m_events[kept++] = ev;
        }
        m_nEventCount = kept;
    }

    void InputTimeConvolver::runBlock(const float* const* input)
    {
        const unsigned q = static_cast<unsigned>(m_nBlockCounter);
        buildBlockRecord(q, input);

        const std::size_t bins = m_nFftBins;
        const std::size_t kernels = static_cast<std::size_t>(2) * m_nChannels;
        const std::size_t ringFrames = m_vOutRing.size() / 2;

        for (unsigned ear = 0; ear < 2; ++ear)
        {
            kiss_fft_cpx* accum = m_vAccum.data() + ear * bins;
            std::fill(accum, accum + bins, kiss_fft_cpx{ 0.f, 0.f });

            for (unsigned p = 0; p < m_nPartitions; ++p)
            {
                if (q < p)
                    break;
                const unsigned record = (q - p) % m_nPartitions;
                for (unsigned c = 0; c < m_nChannels; ++c)
                {
                    const std::size_t tagIndex =
                        static_cast<std::size_t>(record) * m_nChannels + c;
                    const kiss_fft_cpx* kernelBase;
                    const kiss_fft_cpx* spec;

                    unsigned char tag = m_vTagA[tagIndex];
                    if (tag != kInvalidSlot && !m_slots[tag].silent)
                    {
                        kernelBase = m_slots[tag].spectrum.data()
                            + (static_cast<std::size_t>(p) * kernels
                                + ear * m_nChannels + c) * bins;
                        spec = m_vRecordSpectra.data()
                            + ((static_cast<std::size_t>(record) * 2 + 0)
                                * m_nChannels + c) * bins;
                        for (std::size_t b = 0; b < bins; ++b)
                        {
                            accum[b].r += spec[b].r * kernelBase[b].r
                                - spec[b].i * kernelBase[b].i;
                            accum[b].i += spec[b].r * kernelBase[b].i
                                + spec[b].i * kernelBase[b].r;
                        }
                    }
                    tag = m_vTagB[tagIndex];
                    if (tag != kInvalidSlot && !m_slots[tag].silent)
                    {
                        kernelBase = m_slots[tag].spectrum.data()
                            + (static_cast<std::size_t>(p) * kernels
                                + ear * m_nChannels + c) * bins;
                        spec = m_vRecordSpectra.data()
                            + ((static_cast<std::size_t>(record) * 2 + 1)
                                * m_nChannels + c) * bins;
                        for (std::size_t b = 0; b < bins; ++b)
                        {
                            accum[b].r += spec[b].r * kernelBase[b].r
                                - spec[b].i * kernelBase[b].i;
                            accum[b].i += spec[b].r * kernelBase[b].i
                                + spec[b].i * kernelBase[b].r;
                        }
                    }
                }
            }

            kiss_fftri(m_pIFftCfg, accum, m_vTime.data());

            float* overlap = m_vOverlap.data() + ear * m_nBlockSize;
            for (unsigned j = 0; j < m_nFftSize; ++j)
                m_vTime[j] = m_vTime[j] * m_fFftScaler + (j < m_nBlockSize ? overlap[j] : 0.f);
            for (unsigned j = 0; j < m_nBlockSize; ++j)
                overlap[j] = m_vTime[m_nBlockSize + j];

            // The B-frame latency comes from the silent prefill in the ring;
            // each block contributes its own first B samples directly.
            float* ringEar = m_vOutRing.data() + ear * ringFrames;
            for (unsigned j = 0; j < m_nBlockSize; ++j)
                ringEar[(m_nOutWrite + j) % ringFrames] = m_vTime[j];
        }

        m_nOutWrite = (m_nOutWrite + m_nBlockSize) % ringFrames;
        m_nOutLevel += m_nBlockSize;
        ++m_nBlockCounter;
    }

    std::size_t InputTimeConvolver::popOutput(float** output, std::size_t count)
    {
        if (count == 0 || output == nullptr)
            return 0;
        const std::size_t ringFrames = m_vOutRing.size() / 2;
        std::size_t done = 0;
        while (done < count && m_nOutLevel > 0)
        {
            for (unsigned ear = 0; ear < 2; ++ear)
                output[ear][done] = m_vOutRing[ear * ringFrames + m_nOutRead];
            m_nOutRead = (m_nOutRead + 1) % ringFrames;
            --m_nOutLevel;
            ++done;
            ++m_nDelivered;
        }
        return done;
    }

    bool InputTimeConvolver::Process(const float* const* input,
        float** output,
        unsigned nSamples)
    {
        if (!m_bConfigured || m_bEnded)
            return false;
        if (nSamples == 0)
            return true; // null pointers allowed, nothing advances
        if (nSamples > m_nBlockSize || input == nullptr || output == nullptr)
            return false;

        // nSamples <= B means at most one block boundary can be crossed.
        unsigned remaining = nSamples;
        unsigned inputOffset = 0;
        while (remaining > 0)
        {
            const unsigned take = std::min(remaining,
                m_nBlockSize - m_nBlockFill);
            for (unsigned c = 0; c < m_nChannels; ++c)
            {
                std::memcpy(m_vStaging.data()
                        + static_cast<std::size_t>(c) * m_nBlockSize
                        + m_nBlockFill,
                    input[c] + inputOffset, take * sizeof(float));
            }
            m_nBlockFill += take;
            inputOffset += take;
            remaining -= take;
            if (m_nBlockFill == m_nBlockSize)
            {
                const float* blockInput[16];
                for (unsigned c = 0; c < m_nChannels; ++c)
                    blockInput[c] = m_vStaging.data()
                        + static_cast<std::size_t>(c) * m_nBlockSize;
                runBlock(blockInput);
                m_nBlockFill = 0;
            }
        }
        m_nCommitted += nSamples;

        const std::size_t popped = popOutput(output, nSamples);
        return popped == nSamples;
    }

    std::size_t InputTimeConvolver::DrainInputTime(float** output,
        std::size_t capacity)
    {
        if (!m_bConfigured || capacity == 0)
            return 0; // null pointers allowed; nothing advances

        // A stream that ended without any real input never delivers anything,
        // not even the B-frame silent prefill.
        if (m_bDrainStarted && m_nCommitted == 0)
            return 0;

        if (!m_bDrainStarted)
        {
            m_bDrainStarted = true;
            m_bEnded = true;
            if (m_nCommitted == 0)
                return 0; // N = 0 delivers nothing

            if (m_nBlockFill > 0)
            {
                // Finish the final partial block with zero padding.
                for (unsigned c = 0; c < m_nChannels; ++c)
                {
                    float* channel = m_vStaging.data()
                        + static_cast<std::size_t>(c) * m_nBlockSize;
                    std::fill(channel + m_nBlockFill, channel + m_nBlockSize, 0.f);
                }
                const float* blockInput[16];
                for (unsigned c = 0; c < m_nChannels; ++c)
                    blockInput[c] = m_vStaging.data()
                        + static_cast<std::size_t>(c) * m_nBlockSize;
                runBlock(blockInput);
                m_nBlockFill = 0;
            }
            // At most P extra zero blocks are needed to flush the longest tail;
            // one more is kept as headroom against block boundaries.
            m_nDrainBlocksTotal = m_nPartitions + 1;
            m_nDrainBlocksDone = 0;
        }

        const std::uint64_t target =
            m_nCommitted + m_nBlockSize + m_nMaxTaps - 1;
        std::size_t total = 0;
        while (m_nDelivered < target && total < capacity)
        {
            // Never hand out more than the exact N + B + K - 1 stream length.
            const std::size_t want = std::min(capacity - total,
                static_cast<std::size_t>(target - m_nDelivered));
            const std::size_t popped = popOutput(output, want);
            if (popped > 0)
            {
                for (unsigned ear = 0; ear < 2; ++ear)
                    output[ear] += popped;
                total += popped;
                continue;
            }
            if (m_nDrainBlocksDone < m_nDrainBlocksTotal)
            {
                runBlock(nullptr); // pure zero padding: cannot activate events
                ++m_nDrainBlocksDone;
            }
            else
                break;
        }
        return total;
    }

} // namespace spaudio
