/*
 * The contents of this file are subject to the Mozilla Public
 * License Version 1.1 (the "License"); you may not use this file
 * except in compliance with the License. You may obtain a copy of
 * the License at http://www.mozilla.org/MPL/
 *
 * Software distributed under the License is distributed on an "AS
 * IS" basis, WITHOUT WARRANTY OF ANY KIND, either express or
 * implied. See the License for the specific language governing
 * rights and limitations under the License.
 */

///////////////////////////////////////////////////////////////////////////////
//
// Movie tail truncation at a common audio/video sync boundary.
//
// Retained payload bytes are never moved or rewritten and the removed tail is
// never read: planning works from the sample tables alone.  The tables are
// rewritten in the atom tree so that the retained prefix stays described; the
// removed mdat bytes remain behind as unreachable space.  Timestamp
// comparisons stay in exact integer arithmetic: candidate cut points are
// compared as exact rationals between track and movie timescales, never via
// milliseconds or floating point.
//
///////////////////////////////////////////////////////////////////////////////

#include "src/impl.h"

namespace mp4v2 { namespace impl {

namespace {

// ---------------------------------------------------------------------------
// Exact 64x64 -> 128 bit helpers.  A cut candidate has to be compared against
// sample timestamps in several timescales; doing so as a rational keeps the
// result exact.
// ---------------------------------------------------------------------------

struct U128
{
    uint64_t hi;
    uint64_t lo;
};

U128 mulU64( uint64_t a, uint64_t b )
{
    const uint64_t a0 = a & UINT64_C(0xFFFFFFFF);
    const uint64_t a1 = a >> 32;
    const uint64_t b0 = b & UINT64_C(0xFFFFFFFF);
    const uint64_t b1 = b >> 32;

    const uint64_t p00 = a0 * b0;
    const uint64_t p01 = a0 * b1;
    const uint64_t p10 = a1 * b0;
    const uint64_t p11 = a1 * b1;

    const uint64_t mid = ( p00 >> 32 )
                         + ( p01 & UINT64_C(0xFFFFFFFF) )
                         + ( p10 & UINT64_C(0xFFFFFFFF) );

    U128 r;
    r.lo = ( p00 & UINT64_C(0xFFFFFFFF) ) | ( mid << 32 );
    r.hi = p11 + ( p01 >> 32 ) + ( p10 >> 32 ) + ( mid >> 32 );
    return r;
}

int cmpU128( const U128& a, const U128& b )
{
    if ( a.hi != b.hi )
        return a.hi < b.hi ? -1 : 1;
    if ( a.lo != b.lo )
        return a.lo < b.lo ? -1 : 1;
    return 0;
}

// Divides a 128 bit value by a 64 bit divisor and returns the quotient.  The
// caller guarantees the quotient fits in 64 bits.
uint64_t divU128U64( const U128& n, uint64_t d )
{
    ASSERT( d != 0 );

    U128 rem;
    rem.hi = 0;
    rem.lo = 0;

    uint64_t quotient = 0;
    for ( int shift = 127; shift >= 0; --shift ) {
        rem.hi = ( rem.hi << 1 ) | ( rem.lo >> 63 );
        rem.lo = ( rem.lo << 1 )
                 | ( ( shift >= 64 ? ( n.hi >> ( shift - 64 ) )
                                   : ( n.lo >> shift ) ) & 1 );

        quotient <<= 1;
        U128 dd;
        dd.hi = 0;
        dd.lo = d;
        if ( cmpU128( rem, dd ) >= 0 ) {
            const uint64_t borrow = rem.lo < dd.lo ? 1 : 0;
            rem.lo -= dd.lo;
            rem.hi -= dd.hi + borrow;
            quotient |= 1;
        }
    }
    return quotient;
}

uint64_t floorDivU128U64( const U128& n, uint64_t d )
{
    return divU128U64( n, d );
}

} // anonymous namespace

///////////////////////////////////////////////////////////////////////////////
// MP4Track truncation support
///////////////////////////////////////////////////////////////////////////////

MP4Duration MP4Track::TrackDurationToMovieFloor( MP4Duration trackDuration,
                                                 uint32_t movieScale )
{
    if ( trackDuration == 0 )
        return 0;
    const U128 n = mulU64( trackDuration, movieScale );
    return (MP4Duration)floorDivU128U64( n, m_pTimeScaleProperty->GetValue() );
}

// Collects the movie ticks at which this audio track can be cut: every sample
// start and the track end, but only when the value is an exact integer movie
// tick.  The values are produced in increasing order.  Only the stts table is
// read, never payload.
bool MP4Track::CollectAudioBoundaries( uint32_t movieScale,
                                       std::vector<MP4Timestamp>& out )
{
    out.clear();
    const uint64_t scale = m_pTimeScaleProperty->GetValue();
    if ( scale == 0 || movieScale == 0 )
        return false;

    const uint32_t numSamples = GetNumberOfSamples();
    const uint32_t numStts = m_pSttsCountProperty->GetValue();

    MP4SampleId sid = 1;
    uint64_t elapsed = 0;

    // Helper: append an exact movie tick for a track-time boundary.
    struct Local {
        static void add( uint64_t trackTime, uint32_t movieScale,
                         uint64_t scale, std::vector<MP4Timestamp>& out )
        {
            const U128 n = mulU64( trackTime, movieScale );
            const uint64_t q = divU128U64( n, scale );
            const U128 back = mulU64( q, scale );
            if ( cmpU128( back, n ) == 0 )
                out.push_back( (MP4Timestamp)q );
        }
    };

    for ( uint32_t r = 0; r < numStts; ++r ) {
        const uint32_t count = m_pSttsSampleCountProperty->GetValue( r );
        const uint64_t delta = m_pSttsSampleDeltaProperty->GetValue( r );
        for ( uint32_t i = 0; i < count; ++i ) {
            if ( sid > numSamples )
                break;
            Local::add( elapsed, movieScale, scale, out );
            elapsed += delta;
            ++sid;
        }
    }
    // End boundary of the track.
    Local::add( elapsed, movieScale, scale, out );
    return true;
}

// Converts the DTS of a video sample to an integral movie tick.  Returns false
// when the value cannot be represented exactly in the movie timescale.
bool MP4Track::VideoCutToMovie( MP4SampleId sampleId, uint32_t movieScale,
                                MP4Timestamp* cutMovie )
{
    const uint64_t scale = m_pTimeScaleProperty->GetValue();
    if ( scale == 0 || movieScale == 0 )
        return false;

    MP4Timestamp sampleTime = 0;
    GetSampleTimes( sampleId, &sampleTime, NULL );

    const U128 n = mulU64( sampleTime, movieScale );
    const uint64_t q = divU128U64( n, scale );
    const U128 back = mulU64( q, scale );
    if ( cmpU128( back, n ) != 0 )
        return false;

    if ( cutMovie )
        *cutMovie = (MP4Timestamp)q;
    return true;
}

// Validates the layout assumptions for the supported file subset.  Only the
// atom properties are inspected; no payload is read and no pending write
// buffer is flushed.
bool MP4Track::ValidateTruncateTables()
{
    if ( GetTimeScale() == 0 )
        return false;

    MP4Atom* stbl = m_trakAtom.FindAtom( "trak.mdia.minf.stbl" );
    if ( stbl == NULL )
        return false;

    // Exactly one sample description.
    MP4Atom* stsd = m_trakAtom.FindAtom( "trak.mdia.minf.stbl.stsd" );
    if ( stsd == NULL || stsd->GetNumberOfChildAtoms() != 1 )
        return false;

    // No edit list.
    if ( m_trakAtom.FindAtom( "trak.edts" ) != NULL )
        return false;

    // Only a plain stsz table plus stco/co64 is supported; no compact stz2,
    // no fragmented sample tables.
    if ( m_trakAtom.FindAtom( "trak.mdia.minf.stbl.stz2" ) != NULL )
        return false;
    if ( m_stsz_sample_bits != 32 )
        return false;
    if ( m_pChunkOffsetProperty == NULL || m_pChunkCountProperty == NULL )
        return false;
    if ( m_pStscCountProperty == NULL || m_pSttsCountProperty == NULL )
        return false;
    if ( m_pStszSampleCountProperty == NULL )
        return false;

    // Composition offsets must be absent or all zero.
    if ( m_pCttsCountProperty != NULL ) {
        const uint32_t n = m_pCttsCountProperty->GetValue();
        for ( uint32_t i = 0; i < n; ++i ) {
            if ( m_pCttsSampleOffsetProperty->GetValue( i ) != 0 )
                return false;
        }
    }

    // Sample durations must all be positive.
    const uint32_t numStts = m_pSttsCountProperty->GetValue();
    for ( uint32_t i = 0; i < numStts; ++i ) {
        if ( m_pSttsSampleDeltaProperty->GetValue( i ) == 0 )
            return false;
        if ( m_pSttsSampleCountProperty->GetValue( i ) == 0 )
            return false;
    }

    // Chunk table consistency against the sample count.  Samples still held
    // in the in-memory chunk buffer are counted by stsz but have no chunk
    // offset yet, so a file whose samples are all buffered may legitimately
    // have neither a chunk nor an stsc run.
    const uint32_t numSamples = GetNumberOfSamples();
    const uint32_t numChunks = m_pChunkCountProperty->GetValue();
    const uint32_t numStsc = m_pStscCountProperty->GetValue();
    const MP4SampleId pendingCount =
        m_chunkSamples < numSamples ? m_chunkSamples : numSamples;
    const bool anyFlushed = numSamples > pendingCount;
    if ( anyFlushed && numStsc == 0 )
        return false;
    if ( anyFlushed && numChunks == 0 )
        return false;

    MP4SampleId covered = 0;
    for ( uint32_t i = 0; i < numStsc; ++i ) {
        const uint32_t firstChunk = m_pStscFirstChunkProperty->GetValue( i );
        const uint32_t spc = m_pStscSamplesPerChunkProperty->GetValue( i );
        const uint32_t desc = m_pStscSampleDescrIndexProperty->GetValue( i );
        if ( firstChunk == 0 || spc == 0 )
            return false;
        if ( firstChunk > numChunks )
            return false;
        if ( desc != 1 )
            return false; // single description by the supported subset
        if ( i + 1 < numStsc ) {
            const uint32_t next = m_pStscFirstChunkProperty->GetValue( i + 1 );
            if ( next <= firstChunk )
                return false;
            covered += ( next - firstChunk ) * spc;
        } else {
            covered += ( numChunks - firstChunk + 1 ) * spc;
        }
    }

    // stts must describe exactly the sample count.
    uint64_t sttsSamples = 0;
    for ( uint32_t i = 0; i < numStts; ++i )
        sttsSamples += m_pSttsSampleCountProperty->GetValue( i );
    if ( sttsSamples != numSamples )
        return false;

    // Every flushed sample must have a chunk; only the pending tail may not.
    if ( numSamples != 0 && covered + pendingCount != numSamples )
        return false;

    // stss entries, when present, must be in range and non-decreasing.
    if ( m_pStssCountProperty != NULL ) {
        const uint32_t n = m_pStssCountProperty->GetValue();
        uint32_t prev = 0;
        for ( uint32_t i = 0; i < n; ++i ) {
            const uint32_t smp = m_pStssSampleProperty->GetValue( i );
            if ( smp == 0 || smp > numSamples || smp < prev )
                return false;
            prev = smp;
        }
    }

    // Chunk offsets must address real bytes of the file.
    for ( uint32_t i = 0; i < numChunks; ++i ) {
        if ( m_pChunkOffsetProperty->GetValue( i ) > m_File.GetSize() )
            return false;
    }

    // Self-contained data references only.
    MP4Atom* dref = m_trakAtom.FindAtom( "trak.mdia.minf.dinf.dref" );
    if ( dref != NULL ) {
        for ( uint32_t i = 0; i < dref->GetNumberOfChildAtoms(); ++i ) {
            MP4Atom* entry = dref->GetChildAtom( i );
            if ( strcmp( entry->GetType(), "url " ) )
                return false; // external references are unsupported
            if ( ( entry->GetFlags() & 1 ) == 0 )
                return false; // location based url, not self-contained
        }
    }

    // sdtp, when present, must describe exactly the sample count.
    MP4Atom* sdtp = m_trakAtom.FindAtom( "trak.mdia.minf.stbl.sdtp" );
    if ( sdtp != NULL ) {
        MP4BytesProperty* data = NULL;
        if ( sdtp->FindProperty( "data", (MP4Property**)&data ) && data != NULL ) {
            if ( data->GetValueSize() != numSamples )
                return false;
        }
    }

    return true;
}

// Replaces a two-column stts-like table in place.  The entry-count property
// is normally read-only; lift the guard for the duration of the rewrite.
void MP4Track::SetTableCount( MP4Integer32Property* count,
                              MP4Integer32Property* colA,
                              MP4Integer32Property* colB,
                              const std::vector<uint32_t>& valuesA,
                              const std::vector<uint32_t>& valuesB )
{
    const uint32_t n = (uint32_t)valuesA.size();
    count->SetReadOnly( false );
    count->SetValue( n );
    count->SetReadOnly( true );
    colA->SetCount( n );
    colB->SetCount( n );
    for ( uint32_t i = 0; i < n; ++i ) {
        colA->SetValue( valuesA[i], i );
        colB->SetValue( valuesB[i], i );
    }
}

// Rebuilds the stsc table from explicit runs.  The implicit firstSample column
// is recomputed to stay consistent with the new runs.
void MP4Track::RebuildStsc( const std::vector<uint32_t>& firstChunk,
                            const std::vector<uint32_t>& samplesPerChunk,
                            const std::vector<uint32_t>& descIndex )
{
    const uint32_t n = (uint32_t)firstChunk.size();
    m_pStscCountProperty->SetReadOnly( false );
    m_pStscCountProperty->SetValue( n );
    m_pStscCountProperty->SetReadOnly( true );
    m_pStscFirstChunkProperty->SetCount( n );
    m_pStscSamplesPerChunkProperty->SetCount( n );
    m_pStscSampleDescrIndexProperty->SetCount( n );
    m_pStscFirstSampleProperty->SetCount( n );

    MP4SampleId firstSample = 1;
    for ( uint32_t i = 0; i < n; ++i ) {
        m_pStscFirstChunkProperty->SetValue( firstChunk[i], i );
        m_pStscSamplesPerChunkProperty->SetValue( samplesPerChunk[i], i );
        m_pStscSampleDescrIndexProperty->SetValue( descIndex[i], i );
        m_pStscFirstSampleProperty->SetValue( firstSample, i );
        if ( i + 1 < n ) {
            const uint32_t runChunks = firstChunk[i + 1] - firstChunk[i];
            firstSample += runChunks * samplesPerChunk[i];
        }
    }
}

// Builds the retention plan for the prefix of samples whose DTS is strictly
// less than cutMovie.  Only the sample tables and the in-memory buffer
// counters are consulted; no payload is read back and no buffer is flushed.
bool MP4Track::PlanTruncate( MP4Timestamp cutMovie, uint32_t movieScale,
                             TruncatePlan& plan )
{
    const uint64_t trackScale = m_pTimeScaleProperty->GetValue();
    if ( trackScale == 0 || movieScale == 0 )
        return false;

    // cutMovie expressed in track ticks, scaled by movieScale to stay integer:
    // keep a sample when sampleStart * movieScale < cutMovie * trackScale.
    const U128 cutScaled = mulU64( cutMovie, trackScale );

    const uint32_t numSamples = GetNumberOfSamples();
    const uint32_t numStts = m_pSttsCountProperty->GetValue();

    // ---- retained sample count and duration -------------------------------
    MP4SampleId keep = 0;
    uint64_t retainedDuration = 0;
    {
        MP4SampleId sid = 1;
        uint64_t elapsed = 0;
        bool done = false;
        for ( uint32_t r = 0; r < numStts && !done; ++r ) {
            const uint32_t count = m_pSttsSampleCountProperty->GetValue( r );
            const uint64_t delta = m_pSttsSampleDeltaProperty->GetValue( r );
            for ( uint32_t i = 0; i < count; ++i ) {
                if ( sid > numSamples ) { done = true; break; }
                const U128 lhs = mulU64( elapsed, movieScale );
                if ( cmpU128( lhs, cutScaled ) >= 0 ) { done = true; break; }
                ++keep;
                retainedDuration += delta;
                elapsed += delta;
                ++sid;
            }
        }
    }

    plan.keepSamples = keep;
    plan.mediaDuration = retainedDuration;
    plan.movieDuration = TrackDurationToMovieFloor( retainedDuration, movieScale );

    // ---- split retained samples between flushed chunks and the buffer ----
    // The sample table is authoritative for the number of samples.  The
    // trailing m_chunkSamples of them still sit in the in-memory chunk buffer
    // and have no chunk offsets yet; the rest are on disk.  (m_writeSampleId
    // is deliberately not used: a freshly modified handle starts it at 1 even
    // when the file already contains samples.)
    const MP4SampleId pendingCount =
        m_chunkSamples < numSamples ? m_chunkSamples : numSamples;
    const MP4SampleId flushedCount = numSamples - pendingCount;
    plan.keepFlushed = keep < flushedCount ? keep : flushedCount;
    plan.keepPending = keep > flushedCount ? keep - flushedCount : 0;

    // ---- map retained flushed samples onto chunks ------------------------
    // Every retained chunk keeps its absolute offset.  Record how many samples
    // it still contributes so the stsc runs can be rebuilt exactly, including
    // multi-sample chunks and a chunk whose tail is cut away.
    plan.keepChunks = 0;
    plan.chunkKeepCount.clear();

    if ( plan.keepFlushed > 0 ) {
        const uint32_t numChunks = m_pChunkCountProperty->GetValue();
        const uint32_t numStsc = m_pStscCountProperty->GetValue();
        MP4SampleId sample = 0;

        for ( uint32_t run = 0; run < numStsc && sample < plan.keepFlushed; ++run ) {
            const uint32_t firstChunk = m_pStscFirstChunkProperty->GetValue( run );
            const uint32_t spc = m_pStscSamplesPerChunkProperty->GetValue( run );
            uint32_t lastChunk;
            if ( run + 1 < numStsc )
                lastChunk = m_pStscFirstChunkProperty->GetValue( run + 1 ) - 1;
            else
                lastChunk = numChunks;

            for ( uint32_t c = firstChunk; c <= lastChunk; ++c ) {
                const MP4SampleId remaining =
                    (MP4SampleId)( plan.keepFlushed - sample );
                if ( remaining <= 0 )
                    break;
                const uint32_t inChunk = remaining < spc ? remaining : spc;
                plan.chunkKeepCount.push_back( inChunk );
                plan.keepChunks = c;
                sample += inChunk;
                if ( inChunk < spc )
                    break; // a short chunk ends the retained prefix
            }
        }
    }

    // ---- pending (in-memory) samples ------------------------------------
    plan.pendingBytes = 0;
    plan.pendingDuration = 0;
    if ( plan.keepPending > 0 ) {
        // Byte count comes from the recorded sample sizes, never from a read.
        for ( MP4SampleId p = flushedCount + 1;
              p <= flushedCount + plan.keepPending; ++p ) {
            plan.pendingBytes += GetSampleSize( p );
        }
        // Sum the durations of the retained pending samples over stts.
        MP4SampleId s = 1;
        uint64_t pendDur = 0;
        for ( uint32_t r = 0; r < numStts; ++r ) {
            const uint32_t count = m_pSttsSampleCountProperty->GetValue( r );
            const uint64_t delta = m_pSttsSampleDeltaProperty->GetValue( r );
            for ( uint32_t i = 0; i < count; ++i ) {
                if ( s > flushedCount + plan.keepPending )
                    break;
                if ( s > flushedCount )
                    pendDur += delta;
                ++s;
            }
        }
        plan.pendingDuration = pendDur;
    }

    return true;
}

void MP4Track::ResetPendingChunk()
{
    m_sizeOfDataInChunkBuffer = 0;
    m_chunkSamples = 0;
    m_chunkDuration = 0;
}

// Applies a pre-validated plan to the atom tree and the in-memory write state.
void MP4Track::ApplyTruncate( const TruncatePlan& plan )
{
    const uint32_t keep = plan.keepSamples;

    // --- stsz: shrink the sample count and the variable size table. --------
    m_pStszSampleCountProperty->SetReadOnly( false );
    m_pStszSampleCountProperty->SetValue( keep );
    m_pStszSampleCountProperty->SetReadOnly( true );
    if ( m_pStszFixedSampleSizeProperty == NULL ||
         m_pStszFixedSampleSizeProperty->GetValue() == 0 ) {
        if ( m_pStszSampleSizeProperty != NULL )
            m_pStszSampleSizeProperty->SetCount( keep );
    }

    // --- stts: rebuild runs for the retained prefix. ----------------------
    {
        std::vector<uint32_t> counts;
        std::vector<uint32_t> deltas;
        MP4SampleId remaining = keep;
        const uint32_t numStts = m_pSttsCountProperty->GetValue();
        for ( uint32_t i = 0; i < numStts && remaining > 0; ++i ) {
            uint32_t c = m_pSttsSampleCountProperty->GetValue( i );
            const uint32_t d = m_pSttsSampleDeltaProperty->GetValue( i );
            if ( c > remaining )
                c = remaining;
            counts.push_back( c );
            deltas.push_back( d );
            remaining -= c;
        }
        SetTableCount( m_pSttsCountProperty,
                       m_pSttsSampleCountProperty,
                       m_pSttsSampleDeltaProperty,
                       counts, deltas );
    }

    // --- stss: retain sync sample numbers <= keep. ------------------------
    if ( m_pStssCountProperty != NULL ) {
        std::vector<uint32_t> syncs;
        const uint32_t n = m_pStssCountProperty->GetValue();
        for ( uint32_t i = 0; i < n; ++i ) {
            const uint32_t s = m_pStssSampleProperty->GetValue( i );
            if ( s <= keep )
                syncs.push_back( s );
        }
        m_pStssCountProperty->SetReadOnly( false );
        m_pStssCountProperty->SetValue( (uint32_t)syncs.size() );
        m_pStssCountProperty->SetReadOnly( true );
        m_pStssSampleProperty->SetCount( (uint32_t)syncs.size() );
        for ( uint32_t i = 0; i < syncs.size(); ++i )
            m_pStssSampleProperty->SetValue( syncs[i], i );
    }

    // --- sdtp: one dependency byte per retained sample. -------------------
    MP4SdtpAtom* sdtp = static_cast<MP4SdtpAtom*>(
        m_trakAtom.FindAtom( "trak.mdia.minf.stbl.sdtp" ) );
    if ( sdtp != NULL ) {
        if ( keep == 0 ) {
            sdtp->data.SetValueSize( 0 );
            if ( sdtp->data.GetCount() > 0 )
                sdtp->data.SetCount( 0 );
            m_sdtpLog.clear();
        } else {
            const uint32_t take =
                keep < (uint32_t)m_sdtpLog.size()
                    ? keep : (uint32_t)m_sdtpLog.size();
            if ( take < m_sdtpLog.size() )
                m_sdtpLog.resize( take );
            sdtp->data.SetValue( (const uint8_t*)m_sdtpLog.data(), take );
        }
    }

    // --- stco/co64: drop chunk offsets beyond the retained prefix. --------
    {
        const uint32_t numChunks = m_pChunkCountProperty->GetValue();
        if ( plan.keepChunks < numChunks ) {
            if ( m_pChunkOffsetProperty->GetType() == Integer32Property )
                static_cast<MP4Integer32Property*>( m_pChunkOffsetProperty )->
                    SetCount( plan.keepChunks );
            else
                static_cast<MP4Integer64Property*>( m_pChunkOffsetProperty )->
                    SetCount( plan.keepChunks );
            m_pChunkCountProperty->SetReadOnly( false );
            m_pChunkCountProperty->SetValue( plan.keepChunks );
            m_pChunkCountProperty->SetReadOnly( true );
        }
    }

    // --- stsc: rebuild runs from the retained per-chunk sample counts. -----
    // Consecutive chunks sharing a count collapse into one run, which both
    // reproduces the original chunking strategy and shortens a chunk cut in
    // half.  Retained chunks keep their sample description index.
    {
        std::vector<uint32_t> firstChunk;
        std::vector<uint32_t> spc;
        std::vector<uint32_t> desc;

        const uint32_t origStsc = m_pStscCountProperty->GetValue();
        const uint32_t origDesc =
            origStsc > 0 ? m_pStscSampleDescrIndexProperty->GetValue( 0 ) : 1;

        for ( uint32_t i = 0; i < plan.chunkKeepCount.size(); ++i ) {
            const uint32_t chunkId = i + 1;
            const uint32_t count = plan.chunkKeepCount[i];
            if ( count == 0 )
                continue;
            if ( firstChunk.empty() || spc.back() != count ) {
                firstChunk.push_back( chunkId );
                spc.push_back( count );
                desc.push_back( origDesc );
            }
        }

        RebuildStsc( firstChunk, spc, desc );
    }

    // --- media / track duration and modification time. --------------------
    m_pMediaDurationProperty->SetValue( plan.mediaDuration );
    m_pTrackDurationProperty->SetValue( plan.movieDuration );
    UpdateModificationTimes();

    // --- write state: numbering continues after the retained prefix. ------
    m_writeSampleId = keep + 1;
    if ( plan.keepPending == 0 ) {
        ResetPendingChunk();
    } else {
        m_sizeOfDataInChunkBuffer = plan.pendingBytes;
        m_chunkSamples = plan.keepPending;
        m_chunkDuration = plan.pendingDuration;
    }

    // --- invalidate cached lookup positions into the removed tail. --------
    m_cachedSttsIndex = 0;
    m_cachedSttsSid = MP4_INVALID_SAMPLE_ID;
    m_cachedSttsElapsed = 0;
    m_cachedCttsIndex = 0;
    m_cachedCttsSid = MP4_INVALID_SAMPLE_ID;
    MP4Free( m_pCachedReadSample );
    m_pCachedReadSample = NULL;
    m_cachedReadSampleSize = 0;
    m_cachedReadSampleId = MP4_INVALID_SAMPLE_ID;
    m_lastStsdIndex = 0;
    m_lastSampleFile = NULL;
}

///////////////////////////////////////////////////////////////////////////////
// MP4File truncation
///////////////////////////////////////////////////////////////////////////////

bool MP4File::TruncateMovie( MP4Timestamp requestedMovie,
                             MP4Timestamp* actualMovie )
{
    const uint32_t movieScale = GetTimeScale();
    if ( movieScale == 0 )
        return false;

    // Only an already written, writable, self contained file opened with
    // MP4Modify is supported.
    if ( !IsWriteMode() || m_file == NULL || m_file->mode != File::MODE_MODIFY )
        return false;
    if ( m_pRootAtom == NULL )
        return false;

    // Fragmented media is unsupported.
    if ( m_pRootAtom->FindAtom( "moov.mvex" ) != NULL )
        return false;
    if ( m_pRootAtom->FindAtom( "moof" ) != NULL )
        return false;

    const MP4Timestamp movieDuration = GetDuration();
    if ( requestedMovie > movieDuration )
        return false;

    // ---------------------------------------------------------------------
    // 1. Track layout checks: exactly one avc1 video track and at least one
    //    mp4a audio track, nothing else.
    // ---------------------------------------------------------------------
    uint32_t videoTracks = 0;
    uint32_t audioTracks = 0;
    MP4TrackId videoId = MP4_INVALID_TRACK_ID;
    std::vector<MP4Track*> audios;

    const uint32_t numTracks = m_pTracks.Size();
    for ( uint32_t i = 0; i < numTracks; ++i ) {
        MP4Track* track = m_pTracks[i];
        const char* type = track->GetType();
        if ( type == NULL )
            return false;

        MP4Atom* stsd =
            track->GetTrakAtom().FindAtom( "trak.mdia.minf.stbl.stsd" );
        if ( stsd == NULL || stsd->GetNumberOfChildAtoms() != 1 )
            return false;
        const char* entry = stsd->GetChildAtom( 0 )->GetType();

        if ( !strcmp( type, MP4_VIDEO_TRACK_TYPE ) ) {
            if ( strcmp( entry, "avc1" ) )
                return false;
            ++videoTracks;
            videoId = track->GetId();
        } else if ( !strcmp( type, MP4_AUDIO_TRACK_TYPE ) ) {
            if ( strcmp( entry, "mp4a" ) )
                return false;
            ++audioTracks;
            audios.push_back( track );
        } else {
            return false;
        }
    }
    if ( videoTracks != 1 || audioTracks < 1 )
        return false;

    // ---------------------------------------------------------------------
    // 2. Per track table validation, before any state is changed.
    // ---------------------------------------------------------------------
    MP4Track* video = GetTrack( videoId );
    if ( !video->ValidateTruncateTables() )
        return false;
    for ( uint32_t i = 0; i < audios.size(); ++i ) {
        if ( !audios[i]->ValidateTruncateTables() )
            return false;
    }

    // ---------------------------------------------------------------------
    // 3. Choose the common cut point: the latest video sync sample DTS which
    //    is exactly representable as a movie tick, not later than the
    //    request, and which lies on a sample start or end boundary of every
    //    audio track.  Zero is always a candidate.
    // ---------------------------------------------------------------------
    const uint32_t numVideoSamples = video->GetNumberOfSamples();
    const uint64_t vScale = video->GetTimeScale();
    const U128 requestedScaled = mulU64( requestedMovie, vScale );

    // Precompute each audio track's boundary set once.  An empty set means the
    // track has no exact boundaries at all, in which case only zero qualifies.
    std::vector<std::vector<MP4Timestamp> > audioBounds( audios.size() );
    for ( uint32_t a = 0; a < audios.size(); ++a ) {
        if ( !audios[a]->CollectAudioBoundaries( movieScale,
                                                 audioBounds[a] ) )
            return false;
    }

    MP4Timestamp bestCut = 0;

    for ( MP4SampleId sid = 1; sid <= numVideoSamples; ++sid ) {
        MP4Timestamp sampleTime = 0;
        video->GetSampleTimes( sid, &sampleTime, NULL );

        // Candidate DTS must not exceed the request.  Compared as an exact
        // rational: sampleTime * movieScale <= requested * videoScale.
        if ( cmpU128( mulU64( sampleTime, movieScale ), requestedScaled ) > 0 )
            break;

        if ( !video->IsSyncSample( sid ) )
            continue;

        MP4Timestamp cutMovie = 0;
        if ( !video->VideoCutToMovie( sid, movieScale, &cutMovie ) )
            continue;

        bool audioOk = true;
        for ( uint32_t a = 0; a < audios.size() && audioOk; ++a ) {
            const std::vector<MP4Timestamp>& bounds = audioBounds[a];
            if ( !std::binary_search( bounds.begin(), bounds.end(), cutMovie ) )
                audioOk = false;
        }
        if ( !audioOk )
            continue;

        // Candidates arrive in increasing DTS order, so the last acceptable
        // one is the largest not later than the request.
        bestCut = cutMovie;
    }

    const MP4Timestamp actual = bestCut;

    // ---------------------------------------------------------------------
    // 4. Plan every track.  Nothing is mutated yet; a failure leaves all
    //    logical state untouched and no pending buffer is flushed.
    // ---------------------------------------------------------------------
    std::vector<MP4Track*> tracks;
    std::vector<MP4Track::TruncatePlan> plans;
    for ( uint32_t i = 0; i < numTracks; ++i ) {
        MP4Track* track = m_pTracks[i];
        MP4Track::TruncatePlan plan;
        if ( !track->PlanTruncate( actual, movieScale, plan ) )
            return false;
        tracks.push_back( track );
        plans.push_back( plan );
    }

    // ---------------------------------------------------------------------
    // 5. Apply.  Allocation or I/O failures from here on may leave bytes
    //    behind, but the logical tables are only rewritten after planning.
    // ---------------------------------------------------------------------
    for ( uint32_t i = 0; i < tracks.size(); ++i )
        tracks[i]->ApplyTruncate( plans[i] );

    MP4Duration movieDur = 0;
    for ( uint32_t i = 0; i < plans.size(); ++i ) {
        if ( plans[i].movieDuration > movieDur )
            movieDur = plans[i].movieDuration;
    }
    SetDuration( movieDur );
    m_pModificationProperty->SetValue( MP4GetAbsTimestamp() );

    if ( actualMovie != NULL )
        *actualMovie = actual;

    return true;
}

}} // namespace mp4v2::impl

///////////////////////////////////////////////////////////////////////////////
// Public C entry point
///////////////////////////////////////////////////////////////////////////////

extern "C" {

bool MP4TruncateMovie( MP4FileHandle file, MP4Timestamp requestedMovie,
                       MP4Timestamp* actualMovie )
{
    if ( !MP4_IS_VALID_FILE_HANDLE( file ) )
        return false;
    if ( actualMovie == NULL )
        return false;

    try {
        return ((mp4v2::impl::MP4File*)file)->TruncateMovie( requestedMovie,
                                                            actualMovie );
    }
    catch ( mp4v2::impl::Exception* x ) {
        mp4v2::impl::log.errorf( *x );
        delete x;
    }
    catch ( ... ) {
        mp4v2::impl::log.errorf( "%s: failed", __FUNCTION__ );
    }
    return false;
}

} // extern "C"
