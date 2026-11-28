/*****************************************************************
|
|    AP4 - Linear Sample Reader
|
|    Copyright 2002-2009 Axiomatic Systems, LLC
|
|
|    This file is part of Bento4/AP4 (MP4 Atom Processing Library).
|
|    Unless you have obtained Bento4 under a difference license,
|    this version of Bento4 is Bento4|GPL.
|    Bento4|GPL is free software; you can redistribute it and/or modify
|    it under the terms of the GNU General Public License as published by
|    the Free Software Foundation; either version 2, or (at your option)
|    any later version.
|
|    Bento4|GPL is distributed in the hope that it will be useful,
|    but WITHOUT ANY WARRANTY; without even the implied warranty of
|    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
|    GNU General Public License for more details.
|
|    You should have received a copy of the GNU General Public License
|    along with Bento4|GPL; see the file COPYING.  If not, write to the
|    Free Software Foundation, 59 Temple Place - Suite 330, Boston, MA
|    02111-1307, USA.
|
 ****************************************************************/

/*----------------------------------------------------------------------
|   includes
+---------------------------------------------------------------------*/
#include "Ap4LinearReader.h"
#include "Ap4Array.h"
#include "Ap4SampleTable.h"
#include "Ap4MovieFragment.h"
#include "Ap4FragmentSampleTable.h"
#include "Ap4AtomFactory.h"
#include "Ap4ContainerAtom.h"
#include "Ap4TfhdAtom.h"
#include "Ap4TfdtAtom.h"
#include "Ap4TrunAtom.h"
#include "Ap4TfraAtom.h"

/*----------------------------------------------------------------------
|   AP4_LinearReader::AP4_LinearReader
+---------------------------------------------------------------------*/
AP4_LinearReader::AP4_LinearReader(AP4_Movie&      movie,
                                   AP4_ByteStream* fragment_stream) :
    m_Movie(movie),
    m_Fragment(NULL),
    m_FragmentStream(fragment_stream),
    m_CurrentFragmentPosition(0),
    m_NextFragmentPosition(0),
    m_BufferFullness(0),
    m_BufferFullnessPeak(0),
    m_Mfra(NULL),
    m_SeekActive(false)
{
    m_HasFragments = movie.HasFragments();
    if (fragment_stream) {
        fragment_stream->AddReference();
        fragment_stream->Tell(m_CurrentFragmentPosition);
        m_NextFragmentPosition = m_CurrentFragmentPosition;
    }
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::~AP4_LinearReader
+---------------------------------------------------------------------*/
AP4_LinearReader::~AP4_LinearReader()
{
    for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
        delete m_Trackers[i];
    }
    delete m_Fragment;
    delete m_Mfra;
    if (m_FragmentStream) m_FragmentStream->Release();
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::EnableTrack
+---------------------------------------------------------------------*/
AP4_Result 
AP4_LinearReader::EnableTrack(AP4_UI32 track_id)
{
    // check if we don't already have this
    if (FindTracker(track_id)) return AP4_SUCCESS;

    // find the track in the movie
    AP4_Track* track = m_Movie.GetTrack(track_id);
    if (track == NULL) return AP4_ERROR_NO_SUCH_ITEM;
    
    // process this track
    return ProcessTrack(track);
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::FlushQueue
+---------------------------------------------------------------------*/
void
AP4_LinearReader::FlushQueue(Tracker* tracker)
{
    // empty any queued samples
    for (AP4_List<SampleBuffer>::Item* item = tracker->m_Samples.FirstItem();
         item;
         item = item->GetNext()) {
        SampleBuffer* buffer = item->GetData();
        m_BufferFullness -= buffer->m_Data.GetDataSize();
        delete buffer;
    }
    tracker->m_Samples.Clear();
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::FlushQueues
+---------------------------------------------------------------------*/
void
AP4_LinearReader::FlushQueues()
{
    for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
        FlushQueue(m_Trackers[i]);
    }
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::SetSampleIndex
+---------------------------------------------------------------------*/
AP4_Result 
AP4_LinearReader::SetSampleIndex(AP4_UI32 track_id, AP4_UI32 sample_index)
{
    Tracker* tracker = FindTracker(track_id);
    if (tracker == NULL) return AP4_ERROR_INVALID_PARAMETERS;
    assert(tracker->m_SampleTable);
    delete tracker->m_NextSample;
    tracker->m_NextSample = NULL;
    if (sample_index >= tracker->m_SampleTable->GetSampleCount()) {
        return AP4_ERROR_OUT_OF_RANGE;
    }
    tracker->m_Eos = false;
    tracker->m_NextSampleIndex = sample_index;
    
    // empty any queued samples
    for (AP4_List<SampleBuffer>::Item* item = tracker->m_Samples.FirstItem();
         item;
         item = item->GetNext()) {
        SampleBuffer* buffer = item->GetData();
        m_BufferFullness -= buffer->m_Data.GetDataSize();
        delete buffer;
    }
    tracker->m_Samples.Clear();
    
    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::LoadMfra
+---------------------------------------------------------------------*/
AP4_Result
AP4_LinearReader::LoadMfra()
{
    // already loaded (or previously attempted)
    if (m_Mfra) return AP4_SUCCESS;

    // the index can only be read from the fragment stream
    if (m_FragmentStream == NULL) return AP4_ERROR_NOT_SUPPORTED;

    // get the size of the stream (needed)
    AP4_LargeSize stream_size = 0;
    AP4_Result result = m_FragmentStream->GetSize(stream_size);
    if (AP4_FAILED(result)) return result;
    if (stream_size <= 12) return AP4_ERROR_NOT_SUPPORTED;

    // remember where we are
    AP4_Position here = 0;
    result = m_FragmentStream->Tell(here);
    if (AP4_FAILED(result)) return result;

    // read the last 12 bytes, which should be an 'mfro' box
    unsigned char mfro_header[12];
    result = m_FragmentStream->Seek(stream_size-12);
    if (AP4_SUCCEEDED(result)) {
        result = m_FragmentStream->Read(mfro_header, 12);
    }
    if (AP4_SUCCEEDED(result) &&
        mfro_header[0] == 'm' && mfro_header[1] == 'f' &&
        mfro_header[2] == 'r' && mfro_header[3] == 'o') {
        AP4_UI32 mfra_size = AP4_BytesToUInt32BE(&mfro_header[8]);
        if ((AP4_LargeSize)mfra_size > 0 && (AP4_LargeSize)mfra_size < stream_size) {
            result = m_FragmentStream->Seek(stream_size-mfra_size);
            if (AP4_SUCCEEDED(result)) {
                AP4_Atom* atom = NULL;
                AP4_LargeSize available = mfra_size;
                AP4_DefaultAtomFactory atom_factory;
                result = atom_factory.CreateAtomFromStream(*m_FragmentStream, available, atom);
                if (AP4_SUCCEEDED(result)) {
                    m_Mfra = AP4_DYNAMIC_CAST(AP4_ContainerAtom, atom);
                    if (m_Mfra == NULL) {
                        delete atom;
                        result = AP4_ERROR_INVALID_FORMAT;
                    }
                }
            }
        } else {
            result = AP4_ERROR_INVALID_FORMAT;
        }
    } else if (AP4_SUCCEEDED(result)) {
        result = AP4_ERROR_NOT_SUPPORTED;
    }

    // restore the stream position no matter what happened: the index
    // alone must never move the physical read position
    AP4_Result restore_result = m_FragmentStream->Seek(here);
    if (AP4_SUCCEEDED(result)) result = restore_result;

    return result;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::FindTfra
+---------------------------------------------------------------------*/
AP4_TfraAtom*
AP4_LinearReader::FindTfra(AP4_UI32 track_id)
{
    if (m_Mfra == NULL) return NULL;
    for (AP4_List<AP4_Atom>::Item* item = m_Mfra->GetChildren().FirstItem();
                                   item;
                                   item = item->GetNext()) {
        if (item->GetData()->GetType() != AP4_ATOM_TYPE_TFRA) continue;
        AP4_TfraAtom* tfra = AP4_DYNAMIC_CAST(AP4_TfraAtom, item->GetData());
        if (tfra && tfra->GetTrackId() == track_id) return tfra;
    }
    return NULL;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::CountTrafTrunSamples
|
| Validate a tfra (traf, trun, sample) coordinate against the actual
| moof structure, and return the number of samples that precede the
| selected sample inside the selected traf. traf and trun numbers are
| 1-based, counted in physical order across all traf boxes of the moof
| and all trun boxes of that traf respectively. The selected traf must
| belong to 'track_id'.
+---------------------------------------------------------------------*/
AP4_Result
AP4_LinearReader::CountTrafTrunSamples(AP4_ContainerAtom* moof,
                                       AP4_UI32            track_id,
                                       unsigned int        traf_number,
                                       unsigned int        trun_number,
                                       unsigned int        sample_number,
                                       AP4_Ordinal&        samples_before)
{
    samples_before = 0;
    if (moof == NULL) return AP4_ERROR_INVALID_FORMAT;

    // traf numbers count every traf box of the moof in physical order
    unsigned int traf_index = 0;
    AP4_ContainerAtom* target_traf = NULL;
    for (AP4_List<AP4_Atom>::Item* item = moof->GetChildren().FirstItem();
                                   item;
                                   item = item->GetNext()) {
        if (item->GetData()->GetType() != AP4_ATOM_TYPE_TRAF) continue;
        AP4_ContainerAtom* traf = AP4_DYNAMIC_CAST(AP4_ContainerAtom, item->GetData());
        if (traf == NULL) continue;
        ++traf_index;
        if (traf_index == traf_number) {
            target_traf = traf;
            break;
        }
    }
    if (target_traf == NULL) return AP4_ERROR_OUT_OF_RANGE; // no such traf

    // the selected traf must belong to the track of this tfra
    AP4_TfhdAtom* tfhd = AP4_DYNAMIC_CAST(AP4_TfhdAtom,
                                          target_traf->GetChild(AP4_ATOM_TYPE_TFHD));
    if (tfhd == NULL || tfhd->GetTrackId() != track_id) {
        return AP4_ERROR_NO_SUCH_ITEM; // coordinate points at another track
    }

    // walk the trun boxes of that traf in physical order
    unsigned int trun_index = 0;
    for (AP4_List<AP4_Atom>::Item* item = target_traf->GetChildren().FirstItem();
                                   item;
                                   item = item->GetNext()) {
        if (item->GetData()->GetType() != AP4_ATOM_TYPE_TRUN) continue;
        AP4_TrunAtom* trun = AP4_DYNAMIC_CAST(AP4_TrunAtom, item->GetData());
        if (trun == NULL) continue;
        ++trun_index;
        unsigned int run_sample_count = trun->GetEntries().ItemCount();
        if (trun_index == trun_number) {
            // sample numbers are 1-based within the trun
            if (sample_number == 0 || sample_number > run_sample_count) {
                return AP4_ERROR_OUT_OF_RANGE;
            }
            samples_before += (AP4_Ordinal)(sample_number-1);
            return AP4_SUCCESS;
        }
        samples_before += run_sample_count;
    }

    return AP4_ERROR_OUT_OF_RANGE; // trun number out of range
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::ResetTrackerForSeek
|
| Reset the read state of a tracker for an upcoming seek. The seek
| point itself and the number of prefix samples to skip in the anchor
| fragment are preserved, since they are armed separately and must
| survive this reset.
+---------------------------------------------------------------------*/
void
AP4_LinearReader::ResetTrackerForSeek(Tracker* tracker)
{
    if (tracker->m_SampleTableIsOwned) {
        delete tracker->m_SampleTable;
    }
    tracker->m_SampleTable        = NULL;
    tracker->m_SampleTableIsOwned = false;
    delete tracker->m_NextSample;
    tracker->m_NextSample         = NULL;
    tracker->m_NextSampleIndex    = 0;
    tracker->m_NextDts            = 0;
    tracker->m_Eos                = false;
    FlushQueue(tracker);
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::ClearSeekPoints
+---------------------------------------------------------------------*/
void
AP4_LinearReader::ClearSeekPoints()
{
    for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
        m_Trackers[i]->m_SeekPoint.m_Pending      = false;
        m_Trackers[i]->m_SeekPoint.m_Time         = 0;
        m_Trackers[i]->m_SeekPoint.m_MoofOffset   = 0;
        m_Trackers[i]->m_SeekPoint.m_TrafNumber   = 0;
        m_Trackers[i]->m_SeekPoint.m_TrunNumber   = 0;
        m_Trackers[i]->m_SeekPoint.m_SampleNumber = 0;
    }
    m_SeekActive = false;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::ResolveSeekPoint
|
| Pick the last tfra entry of this track whose time is not later than
| the requested time (on a time tie, the last entry in the table wins),
| then validate the (moof, traf, trun, sample) coordinate.
+---------------------------------------------------------------------*/
AP4_Result
AP4_LinearReader::ResolveSeekPoint(Tracker*      tracker,
                                   AP4_TfraAtom* tfra,
                                   AP4_UI32      time_ms,
                                   AP4_UI32*     actual_time_ms)
{
    AP4_Array<AP4_TfraAtom::Entry>& entries = tfra->GetEntries();
    if (entries.ItemCount() == 0) return AP4_ERROR_NOT_SUPPORTED;

    AP4_UI64 media_time = AP4_ConvertTime(time_ms, 1000, tracker->m_Track->GetMediaTimeScale());

    // select the last entry whose time is not later than the requested
    // time. Scanning in table order and overwriting on every match makes
    // equal (or otherwise unsorted) times resolve to the last listed
    // entry, without assuming ascending order.
    int selected = -1;
    for (unsigned int i=0; i<entries.ItemCount(); i++) {
        if (entries[i].m_Time <= media_time) {
            selected = (int)i;
        }
    }
    if (selected < 0) return AP4_ERROR_OUT_OF_RANGE; // no time predecessor

    const AP4_TfraAtom::Entry& entry = entries[selected];

    // traf, trun and sample numbers are 1-based, so a zero coordinate
    // is invalid. (The moof offset may legitimately be 0 when the
    // fragment stream itself starts at the moof.)
    if (entry.m_TrafNumber   == 0)                  return AP4_ERROR_INVALID_PARAMETERS;
    if (entry.m_TrunNumber   == 0)                  return AP4_ERROR_INVALID_PARAMETERS;
    if (entry.m_SampleNumber == 0)                  return AP4_ERROR_INVALID_PARAMETERS;
    AP4_LargeSize stream_size = 0;
    if (m_FragmentStream == NULL) return AP4_ERROR_INVALID_STATE;
    AP4_Result result = m_FragmentStream->GetSize(stream_size);
    if (AP4_FAILED(result)) return result;
    if (entry.m_MoofOffset >= stream_size) return AP4_ERROR_OUT_OF_RANGE;

    // parse only the moof box at the indexed location
    AP4_Position here = 0;
    m_FragmentStream->Tell(here);
    result = m_FragmentStream->Seek(entry.m_MoofOffset);
    if (AP4_FAILED(result)) return result;
    AP4_Atom* atom = NULL;
    AP4_DefaultAtomFactory atom_factory;
    result = atom_factory.CreateAtomFromStream(*m_FragmentStream, atom);
    AP4_ContainerAtom* moof = AP4_DYNAMIC_CAST(AP4_ContainerAtom, atom);
    if (AP4_SUCCEEDED(result) && moof == NULL) {
        result = AP4_ERROR_INVALID_FORMAT;
    }
    if (AP4_SUCCEEDED(result) && moof->GetType() != AP4_ATOM_TYPE_MOOF) {
        result = AP4_ERROR_INVALID_FORMAT;
    }

    AP4_Ordinal samples_before = 0;
    if (AP4_SUCCEEDED(result)) {
        result = CountTrafTrunSamples(moof,
                                      tracker->m_Track->GetId(),
                                      entry.m_TrafNumber,
                                      entry.m_TrunNumber,
                                      entry.m_SampleNumber,
                                      samples_before);
    }

    delete atom; // frees the moof and everything it contains
    m_FragmentStream->Seek(here); // restore position; no media payload was read

    if (AP4_FAILED(result)) return result;

    // arm the per-tracker seek state
    tracker->m_SeekPoint.m_Pending      = true;
    tracker->m_SeekPoint.m_Time         = entry.m_Time;
    tracker->m_SeekPoint.m_MoofOffset   = entry.m_MoofOffset;
    tracker->m_SeekPoint.m_TrafNumber   = entry.m_TrafNumber;
    tracker->m_SeekPoint.m_TrunNumber   = entry.m_TrunNumber;
    tracker->m_SeekPoint.m_SampleNumber = entry.m_SampleNumber;
    tracker->m_SkipSampleCount          = samples_before;

    // the reported time is this track's selected entry time, in ms,
    // rounded down
    if (actual_time_ms) {
        AP4_UI64 ms = entry.m_Time * 1000ULL;
        AP4_UI32 time_scale = tracker->m_Track->GetMediaTimeScale();
        if (time_scale == 0) return AP4_ERROR_INVALID_STATE;
        *actual_time_ms = (AP4_UI32)(ms / (AP4_UI64)time_scale);
    }

    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::SeekTo
+---------------------------------------------------------------------*/
AP4_Result
AP4_LinearReader::SeekTo(AP4_UI32 time_ms, AP4_UI32* actual_time_ms)
{
    if (actual_time_ms) *actual_time_ms = time_ms; // default

    // we only support fragmented sources for now
    if (!m_HasFragments) return AP4_ERROR_NOT_SUPPORTED;

    // load the mfra index (reads only the tail of the stream)
    AP4_Result result = LoadMfra();
    if (AP4_FAILED(result)) return result;
    if (m_Mfra == NULL)   return AP4_ERROR_NOT_SUPPORTED;

    // each enabled track resolves its own anchor from its own tfra:
    // entry indices, time bases and anchor fragments are per-track and
    // must never be shared across tracks
    AP4_UI32 selected_time_ms = 0;
    bool     have_selected_time = false;
    AP4_Position physical_position = 0;
    bool     have_physical_position = false;
    for (unsigned int t=0; t<m_Trackers.ItemCount(); t++) {
        Tracker* tracker = m_Trackers[t];
        AP4_TfraAtom* tfra = FindTfra(tracker->m_Track->GetId());
        if (tfra == NULL) {
            // an enabled track without an index cannot be positioned
            ClearSeekPoints();
            return AP4_ERROR_NOT_SUPPORTED;
        }

        AP4_UI32 track_actual_ms = 0;
        result = ResolveSeekPoint(tracker, tfra, time_ms, &track_actual_ms);
        if (AP4_FAILED(result)) {
            ClearSeekPoints();
            return result;
        }

        // actual_time_ms is the earliest of the per-track selected
        // times (already rounded down to whole milliseconds)
        if (!have_selected_time || track_actual_ms < selected_time_ms) {
            selected_time_ms   = track_actual_ms;
            have_selected_time = true;
        }

        // the physical read start is chosen by real file position,
        // which is independent of the millisecond time
        if (!have_physical_position ||
            tracker->m_SeekPoint.m_MoofOffset < physical_position) {
            physical_position      = tracker->m_SeekPoint.m_MoofOffset;
            have_physical_position = true;
        }
    }

    if (!have_physical_position) {
        ClearSeekPoints();
        return AP4_FAILURE;
    }

    // flush any samples queued before the seek so they can never be
    // delivered again, and reset all per-tracker read state
    for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
        ResetTrackerForSeek(m_Trackers[i]);
        m_Trackers[i]->m_SeekPoint.m_Pending = true; // re-arm after the reset
    }

    // the next fragment scan starts at the earliest anchor moof
    delete m_Fragment;
    m_Fragment = NULL;
    m_NextFragmentPosition = physical_position;
    m_CurrentFragmentPosition = physical_position;
    m_SeekActive = true;

    if (actual_time_ms) *actual_time_ms = selected_time_ms;

    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::ProcessTrack
+---------------------------------------------------------------------*/
AP4_Result
AP4_LinearReader::ProcessTrack(AP4_Track* track) 
{
    // create a new entry for the track
    Tracker* tracker = new Tracker(track);
    tracker->m_SampleTable = track->GetSampleTable();
    return m_Trackers.Append(tracker);
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::ProcessMoof
+---------------------------------------------------------------------*/
AP4_Result
AP4_LinearReader::ProcessMoof(AP4_ContainerAtom* moof,
                              AP4_Position       moof_offset,
                              AP4_Position       mdat_payload_offset)
{
    AP4_Result result;

    // create a new fragment
    delete m_Fragment;
    m_Fragment = new AP4_MovieFragment(moof);

    // update the trackers
    AP4_Array<AP4_UI32> ids;
    m_Fragment->GetTrackIds(ids);
    for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
        Tracker* tracker = m_Trackers[i];
        if (tracker->m_SampleTableIsOwned) {
            delete tracker->m_SampleTable;
        }
        tracker->m_SampleTable = NULL;
        tracker->m_NextSampleIndex = 0;

        // while a seek is in progress, a tracker whose anchor moof is
        // later than this one must not expose any sample from this
        // fragment, even if its traf happens to be present
        bool at_anchor = false;
        if (m_SeekActive && tracker->m_SeekPoint.m_Pending) {
            if (moof_offset < tracker->m_SeekPoint.m_MoofOffset) {
                continue;
            }
            if (moof_offset == tracker->m_SeekPoint.m_MoofOffset) {
                at_anchor = true;
            } else {
                // the anchor moof was skipped: the index coordinate is
                // not reachable from the current read position
                return AP4_ERROR_INVALID_STATE;
            }
        }

        for (unsigned int j=0; j<ids.ItemCount(); j++) {
            if (ids[j] != tracker->m_Track->GetId()) continue;

            AP4_FragmentSampleTable* sample_table = NULL;
            result = m_Fragment->CreateSampleTable(&m_Movie,
                                                   ids[j],
                                                   m_FragmentStream,
                                                   moof_offset,
                                                   mdat_payload_offset,
                                                   tracker->m_NextDts,
                                                   sample_table);
            if (AP4_FAILED(result)) return result;
            tracker->m_SampleTable = sample_table;
            tracker->m_SampleTableIsOwned = true;
            tracker->m_Eos = false;

            if (at_anchor) {
                // position the tracker on the exact sample selected by
                // the tfra entry instead of the first sample of the traf
                AP4_Ordinal skip = tracker->m_SkipSampleCount;
                if (skip >= sample_table->GetSampleCount()) {
                    return AP4_ERROR_OUT_OF_RANGE;
                }

                // the skipped samples still belong to this fragment's
                // decode timeline: account for their durations so that
                // later fragments without a tfdt keep a correct clock
                AP4_UI64 prefix_duration = 0;
                for (AP4_Ordinal k=0; k<skip; k++) {
                    AP4_Sample skipped;
                    result = sample_table->GetSample(k, skipped);
                    if (AP4_FAILED(result)) return result;
                    prefix_duration += skipped.GetDuration();
                }
                AP4_TfdtAtom* tfdt = NULL;
                AP4_ContainerAtom* traf = NULL;
                if (AP4_SUCCEEDED(m_Fragment->GetTrafAtom(ids[j], traf))) {
                    tfdt = AP4_DYNAMIC_CAST(AP4_TfdtAtom,
                                           traf->GetChild(AP4_ATOM_TYPE_TFDT));
                }
                if (tfdt) {
                    // the table origin is the tfdt base; m_NextDts must
                    // be the DTS just after the skipped prefix
                    AP4_Sample last_skipped;
                    if (skip > 0) {
                        result = sample_table->GetSample(skip-1, last_skipped);
                        if (AP4_FAILED(result)) return result;
                        tracker->m_NextDts = last_skipped.GetDts() +
                                             last_skipped.GetDuration();
                    } else {
                        tracker->m_NextDts = tfdt->GetBaseMediaDecodeTime();
                    }
                } else {
                    // no tfdt in this traf: the table was built on the
                    // inherited origin, extend it by the skipped prefix
                    tracker->m_NextDts += prefix_duration;
                }

                tracker->m_NextSampleIndex = skip;
                tracker->m_SkipSampleCount = 0;
                tracker->m_SeekPoint.m_Pending = false;
            }
            break;
        }

        // an anchor was expected in this moof but the track has no traf
        // here: the index coordinate was stale or wrong
        if (at_anchor && tracker->m_SampleTable == NULL) {
            return AP4_ERROR_NO_SUCH_ITEM;
        }
    }

    // the seek completes once every tracker has reached its own anchor
    if (m_SeekActive) {
        bool still_pending = false;
        for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
            if (m_Trackers[i]->m_SeekPoint.m_Pending) {
                still_pending = true;
                break;
            }
        }
        if (!still_pending) m_SeekActive = false;
    }

    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::AdvanceFragment
+---------------------------------------------------------------------*/
AP4_Result
AP4_LinearReader::AdvanceFragment()
{
    AP4_Result result;
     
    // go the the start of the next fragment
    result = m_FragmentStream->Seek(m_NextFragmentPosition);
    if (AP4_FAILED(result)) return result;
    m_CurrentFragmentPosition = m_NextFragmentPosition;

    // read atoms until we find a moof
    assert(m_HasFragments);
    if (!m_FragmentStream) return AP4_ERROR_INVALID_STATE;
    AP4_DefaultAtomFactory atom_factory;
    do {
        AP4_Atom* atom = NULL;
        AP4_Position last_position = 0;
        m_FragmentStream->Tell(last_position);
        result = atom_factory.CreateAtomFromStream(*m_FragmentStream, atom);
        if (AP4_SUCCEEDED(result)) {
            if (atom->GetType() == AP4_ATOM_TYPE_MOOF) {
                AP4_ContainerAtom* moof = AP4_DYNAMIC_CAST(AP4_ContainerAtom, atom);
                if (moof) {
                    // remember where the moof started
                    m_CurrentFragmentPosition = last_position;

                    // remember where we are in the stream
                    AP4_Position position = 0;
                    m_FragmentStream->Tell(position);
        
                    // process the movie fragment
                    result = ProcessMoof(moof, position-atom->GetSize(), position+8);
                    if (AP4_FAILED(result)) return result;

                    // compute where the next fragment will be
                    AP4_UI32 size;
                    AP4_UI32 type;
                    m_FragmentStream->Tell(position);
                    result = m_FragmentStream->ReadUI32(size);
                    if (AP4_FAILED(result)) return AP4_SUCCESS; // can't read more
                    result = m_FragmentStream->ReadUI32(type);
                    if (AP4_FAILED(result)) return AP4_SUCCESS; // can't read more
                    if (size == 0) {
                        m_NextFragmentPosition = 0;
                    } else if (size == 1) {
                        AP4_UI64 size_64 = 0;
                        result = m_FragmentStream->ReadUI64(size_64);
                        if (AP4_FAILED(result)) return AP4_SUCCESS; // can't read more
                        m_NextFragmentPosition = position+size_64;
                    } else {
                        m_NextFragmentPosition = position+size;
                    }
                    return AP4_SUCCESS;
                } else {
                    delete atom;
                }
            } else {
                delete atom;
            }            
        }
    } while (AP4_SUCCEEDED(result));
        
    return AP4_ERROR_EOS;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::Advance
+---------------------------------------------------------------------*/
AP4_Result
AP4_LinearReader::Advance(bool read_data)
{

    AP4_UI64 min_offset = (AP4_UI64)(-1);
    Tracker* next_tracker = NULL;
    for (;;) {
        for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
            Tracker* tracker = m_Trackers[i];
            if (tracker->m_Eos) continue;
            if (tracker->m_SampleTable == NULL) continue;
            
            // get the next sample unless we have it already
            if (tracker->m_NextSample == NULL) {
                if (tracker->m_NextSampleIndex >= tracker->m_SampleTable->GetSampleCount()) {
                    if (!m_HasFragments) tracker->m_Eos = true;
                    if (tracker->m_SampleTableIsOwned) {
                        delete tracker->m_SampleTable;
                        tracker->m_SampleTable = NULL;
                    }
                    continue;
                }
                tracker->m_NextSample = new AP4_Sample();
                AP4_Result result = tracker->m_SampleTable->GetSample(tracker->m_NextSampleIndex, *tracker->m_NextSample);
                if (AP4_FAILED(result)) {
                    tracker->m_Eos = true;
                    delete tracker->m_NextSample;
                    tracker->m_NextSample = NULL;
                    continue;
                }
                tracker->m_NextDts += tracker->m_NextSample->GetDuration();
            }
            assert(tracker->m_NextSample);
            
            AP4_UI64 offset = tracker->m_NextSample->GetOffset();
            if (offset < min_offset) {
                min_offset = offset;
                next_tracker = tracker;
            }
        }
        
        if (next_tracker) break;
        if (m_HasFragments) {
            AP4_Result result = AdvanceFragment();
            if (AP4_FAILED(result)) return result;
        } else {
            break;
        }
    }
 
    if (next_tracker) {
        // read the sample into a buffer
        assert(next_tracker->m_NextSample);
        SampleBuffer* buffer = new SampleBuffer(next_tracker->m_NextSample);
        AP4_Result result;
        if (read_data) {
            if (next_tracker->m_Reader) {
                result = next_tracker->m_Reader->ReadSampleData(*buffer->m_Sample, buffer->m_Data);
            } else {
                result = buffer->m_Sample->ReadData(buffer->m_Data);
            }
            if (AP4_FAILED(result)) {
                delete buffer;
                next_tracker->m_NextSample = NULL;
                return result;
            }

            // detach the sample from its source now that we've read its data
            buffer->m_Sample->Detach();
        }
        
        // add the buffer to the queue
        next_tracker->m_Samples.Add(buffer);
        m_BufferFullness += buffer->m_Data.GetDataSize();
        if (m_BufferFullness > m_BufferFullnessPeak) {
            m_BufferFullnessPeak = m_BufferFullness;
        }
        next_tracker->m_NextSample = NULL;
        next_tracker->m_NextSampleIndex++;
        return AP4_SUCCESS;
    } 
    
    return AP4_ERROR_EOS;   
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::PopSample
+---------------------------------------------------------------------*/
bool
AP4_LinearReader::PopSample(Tracker*        tracker, 
                            AP4_Sample&     sample, 
                            AP4_DataBuffer* sample_data)
{
    SampleBuffer* head = NULL;
    if (AP4_SUCCEEDED(tracker->m_Samples.PopHead(head)) && head) {
        assert(head->m_Sample);
        sample = *head->m_Sample;
        if (sample_data) {
            sample_data->SetData(head->m_Data.GetData(), head->m_Data.GetDataSize());
        }
        assert(m_BufferFullness >= head->m_Data.GetDataSize());
        m_BufferFullness -= head->m_Data.GetDataSize();
        delete head;
        return true;
    }
    
    return false;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::ReadNextSample
+---------------------------------------------------------------------*/
AP4_Result 
AP4_LinearReader::ReadNextSample(AP4_UI32        track_id,
                                 AP4_Sample&     sample,
                                 AP4_DataBuffer& sample_data)
{
    if (m_Trackers.ItemCount() == 0) {
        return AP4_ERROR_NO_SUCH_ITEM;
    }
    
    // look for a sample from a specific track
    Tracker* tracker = FindTracker(track_id);
    if (tracker == NULL) return AP4_ERROR_INVALID_PARAMETERS;
    for(;;) {
        // pop a sample if we can
        if (PopSample(tracker, sample, &sample_data)) return AP4_SUCCESS;

        // don't continue if we've reached the end of that tracker
        if (tracker->m_Eos) return AP4_ERROR_EOS;

        AP4_Result result = Advance();
        if (AP4_FAILED(result)) return result;
    }
        
    // unreachable - return AP4_ERROR_EOS;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::ReadNextSample
+---------------------------------------------------------------------*/
AP4_Result 
AP4_LinearReader::ReadNextSample(AP4_Sample&     sample,
                                 AP4_DataBuffer* sample_data,
                                 AP4_UI32&       track_id)
{
    if (m_Trackers.ItemCount() == 0) {
        track_id = 0;
        return AP4_ERROR_NO_SUCH_ITEM;
    }
    
    // return the oldest buffered sample, if any
    AP4_UI64 min_offset = (AP4_UI64)(-1);
    Tracker* next_tracker = NULL;
    for (;;) {
        for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
            Tracker* tracker = m_Trackers[i];
            if (tracker->m_Eos) continue;
            
            AP4_List<SampleBuffer>::Item* item = tracker->m_Samples.FirstItem();
            if (item) {
                AP4_UI64 offset = item->GetData()->m_Sample->GetOffset();
                if (offset < min_offset) {
                    min_offset = offset;
                    next_tracker = tracker;
                }
            }
        }
        
        // return the sample if we have found a tracker
        if (next_tracker) {
            PopSample(next_tracker, sample, sample_data);
            track_id = next_tracker->m_Track->GetId();
            return AP4_SUCCESS;
        }
        
        // nothing found, read one more sample
        AP4_Result result = Advance(sample_data != NULL);
        if (AP4_FAILED(result)) return result;
    }
    
    // unreachable - return AP4_ERROR_EOS;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::ReadNextSample
+---------------------------------------------------------------------*/
AP4_Result 
AP4_LinearReader::ReadNextSample(AP4_Sample&     sample,
                                 AP4_DataBuffer& sample_data,
                                 AP4_UI32&       track_id)
{
    return ReadNextSample(sample, &sample_data, track_id);
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::GetNextSample
+---------------------------------------------------------------------*/
AP4_Result 
AP4_LinearReader::GetNextSample(AP4_Sample& sample, AP4_UI32& track_id)
{
    return ReadNextSample(sample, NULL, track_id);
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::FindTracker
+---------------------------------------------------------------------*/
AP4_LinearReader::Tracker*
AP4_LinearReader::FindTracker(AP4_UI32 track_id)
{
    for (unsigned int i=0; i<m_Trackers.ItemCount(); i++) {
        if (m_Trackers[i]->m_Track->GetId() == track_id) return m_Trackers[i];
    }
    
    // not found
    return NULL;
}

/*----------------------------------------------------------------------
|   AP4_LinearReader::Tracker::~Tracker
+---------------------------------------------------------------------*/
AP4_LinearReader::Tracker::~Tracker()
{
    if (m_SampleTableIsOwned) delete m_SampleTable;
    m_Samples.DeleteReferences();
    delete m_NextSample;
    delete m_Reader;
}

/*----------------------------------------------------------------------
|   AP4_DecryptingSampleReader::ReadSampleData
+---------------------------------------------------------------------*/
AP4_Result 
AP4_DecryptingSampleReader::ReadSampleData(AP4_Sample&     sample, 
                                           AP4_DataBuffer& sample_data)
{
    AP4_Result result = sample.ReadData(m_DataBuffer);
    if (AP4_FAILED(result)) return result;

    return m_Decrypter->DecryptSampleData(m_DataBuffer, sample_data);
}
