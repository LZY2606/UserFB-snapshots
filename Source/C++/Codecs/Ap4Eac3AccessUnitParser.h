/*****************************************************************
|
|    AP4 - E-AC-3 Access Unit Parser
|
|    Copyright 2002-2020 Axiomatic Systems, LLC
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

#ifndef _AP4_EAC3_ACCESS_UNIT_PARSER_H_
#define _AP4_EAC3_ACCESS_UNIT_PARSER_H_

/*----------------------------------------------------------------------
|   includes
+---------------------------------------------------------------------*/
#include "Ap4Types.h"
#include "Ap4Results.h"
#include "Ap4DataBuffer.h"
#include "Ap4Array.h"
#include "Ap4Dec3Atom.h"
#include "Ap4BitStream.h"   /* AP4_BITSTREAM_FLAG_EOS, AP4_ERROR_CORRUPTED_BITSTREAM */

/*----------------------------------------------------------------------
|   constants
+---------------------------------------------------------------------*/
/* An E-AC-3 sync frame carries numblkscod 1/2/3/6 audio blocks, each
   block is 256 samples, so a complete MP4 access unit always holds
   exactly six blocks (1536 samples) for every substream. */
#define AP4_EAC3_BLOCKS_PER_ACCESS_UNIT        6
#define AP4_EAC3_ACCESS_UNIT_SAMPLE_DURATION   (AP4_EAC3_BLOCKS_PER_ACCESS_UNIT * 256) /* 1536 */

/* frmsiz is 11 bits and the frame size is (frmsiz+1)*2 bytes */
#define AP4_EAC3_MAX_SYNC_FRAME_SIZE           4096

/* Program topology limits from ETSI TS 102 366 E.1.3/F.2 */
#define AP4_EAC3_MAX_INDEPENDENT_SUBSTREAMS    8
#define AP4_EAC3_MAX_DEPENDENT_SUBSTREAMS      8

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnit
|
|   One complete E-AC-3 access unit: the concatenation, in original
|   stream order, of every sync frame that makes up six audio blocks
|   for all substreams of one or more simultaneous programs, plus the
|   aggregated EC3SpecificBox topology.
|
|   The object owns its data; returning it from FindAccessUnit hands
|   ownership of an independent copy to the caller. Later Feed /
|   FindAccessUnit / Reset calls on the parser never modify it.
+---------------------------------------------------------------------*/
class AP4_Eac3AccessUnit {
public:
    // constructor
    AP4_Eac3AccessUnit() : m_SampleRate(0), m_Duration(AP4_EAC3_ACCESS_UNIT_SAMPLE_DURATION) {}

    // members
    AP4_DataBuffer                     m_Data;       /* grouped sync frames, big-endian normalized */
    AP4_Array<AP4_Dec3Atom::SubStream> m_SubStreams; /* one entry per independent substream */
    AP4_UI32                           m_SampleRate; /* 48000 / 44100 / 32000 */
    AP4_UI32                           m_Duration;   /* always AP4_EAC3_ACCESS_UNIT_SAMPLE_DURATION */
};

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser
|
|   Streaming parser that turns an arbitrary byte feed of one or more
|   E-AC-3 programs into complete access units.
|
|   Feed() follows the same in/out buffer_size convention as
|   AP4_Eac3Parser::Feed. FindAccessUnit() returns:
|     AP4_SUCCESS                 - one complete unit delivered
|     AP4_ERROR_NOT_ENOUGH_DATA   - need more bytes (result untouched)
|     AP4_ERROR_EOS               - stream drained cleanly
|     AP4_ERROR_CORRUPTED_BITSTREAM - invalid stream (parser is terminal)
+---------------------------------------------------------------------*/
class AP4_Eac3AccessUnitParser {
public:
    // constructor and destructor
    AP4_Eac3AccessUnitParser();
    ~AP4_Eac3AccessUnitParser();

    // methods
    AP4_Result Reset();

    AP4_Result Feed(const AP4_UI08* buffer,
                    AP4_Size*       buffer_size,
                    AP4_Flags       flags = 0);

    AP4_Size   GetBytesFree();

    AP4_Result FindAccessUnit(AP4_Eac3AccessUnit& unit);

    // Compute the EC3SpecificBox data_rate (kbps, 13-bit field) for one
    // unit: ceil(sample_bytes * 8 * sample_rate / (1536 * 1000)).
    // Returns AP4_ERROR_OUT_OF_RANGE when the value does not fit 13 bits.
    static AP4_Result ComputeDataRate(AP4_Size  sample_bytes,
                                       AP4_UI32  sample_rate,
                                       AP4_UI32& data_rate);

private:
    // types
    struct FrameInfo {
        FrameInfo() :
            m_Strmtyp(0), m_Substreamid(0), m_Frmsiz(0), m_FrameSize(0),
            m_Fscod(0), m_Numblkscod(0), m_Blocks(0), m_Acmod(0),
            m_Lfeon(0), m_Bsid(0), m_Bsmod(0), m_Chanmape(0),
            m_Chanmap(0) {}
        AP4_UI32 m_Strmtyp;
        AP4_UI32 m_Substreamid;
        AP4_UI32 m_Frmsiz;
        AP4_UI32 m_FrameSize;
        AP4_UI32 m_Fscod;
        AP4_UI32 m_Numblkscod;
        AP4_UI32 m_Blocks;
        AP4_UI32 m_Acmod;
        AP4_UI32 m_Lfeon;
        AP4_UI32 m_Bsid;
        AP4_UI32 m_Bsmod;
        AP4_UI32 m_Chanmape;
        AP4_UI32 m_Chanmap;
    };

    struct SlotInfo {
        SlotInfo() : m_Independent(0), m_Id(0), m_Parent(0),
                     m_Fscod(0), m_Bsid(0), m_Bsmod(0), m_Acmod(0),
                     m_Lfeon(0), m_Chanmap(0) {}
        AP4_UI32 m_Independent; /* 1 for an independent slot, 0 for dependent */
        AP4_UI32 m_Id;          /* substreamid */
        AP4_UI32 m_Parent;      /* independent entry index for dependent slots */
        AP4_UI32 m_Fscod;
        AP4_UI32 m_Bsid;
        AP4_UI32 m_Bsmod;
        AP4_UI32 m_Acmod;
        AP4_UI32 m_Lfeon;
        AP4_UI32 m_Chanmap;
    };

    // methods
    AP4_Result Pump(AP4_Eac3AccessUnit& unit, bool& unit_ready);
    AP4_Result ExtractNextFrame(AP4_DataBuffer& frame, FrameInfo& info);
    AP4_Result ParseBsi(const AP4_UI08* frame, AP4_Size frame_size, FrameInfo& info);
    AP4_Result AcceptFrame(const FrameInfo& info,
                           const AP4_UI08* bytes,
                           AP4_Eac3AccessUnit& unit,
                           bool& unit_ready);
    AP4_Result AddGroupFrame(const FrameInfo& info, const AP4_UI08* bytes);
    AP4_Result StartGroupFrame(const FrameInfo& info, const AP4_UI08* bytes);
    AP4_Result CloseCurrentGroup();
    void       FillUnit(AP4_Eac3AccessUnit& unit);
    void       ResetAssembly();
    void       Fail();
    void       ConsumeInput(AP4_Size bytes);
    bool       SlotMatches(const SlotInfo& slot, const FrameInfo& info) const;
    static AP4_UI32 MapChanmapToChanLoc(AP4_UI32 chanmap);

    // members
    AP4_DataBuffer m_Input;          /* fed bytes not yet framed */
    bool           m_Eos;             /* EOS flag received */
    bool           m_Fatal;           /* terminal corrupted state */
    bool           m_Drained;        /* clean EOS fully delivered */
    bool           m_StreamStarted;  /* first sync frame located */
    bool           m_EndianKnown;
    bool           m_LittleEndian;

    /* assembly state for the unit currently being collected */
    AP4_DataBuffer                     m_AuData;
    AP4_Array<AP4_Dec3Atom::SubStream> m_Entries; /* one per independent program */
    AP4_Array<SlotInfo>                 m_Slots;    /* expected frame template per time group */
    bool                               m_RateKnown;
    bool                               m_TopoKnown;
    AP4_UI32                           m_SampleRate;
    AP4_UI32                           m_BlocksPerFrame;
    AP4_UI32                           m_GroupsPerAu; /* 6 / blocks per frame */
    AP4_UI32                           m_GroupSeen;   /* frames in the current time group */
    AP4_UI32                           m_AuGroups;     /* closed groups in the current unit */
};

#endif // _AP4_EAC3_ACCESS_UNIT_PARSER_H_
