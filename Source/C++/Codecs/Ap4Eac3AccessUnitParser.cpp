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

/*----------------------------------------------------------------------
|   includes
+---------------------------------------------------------------------*/
#include <string.h>

#include "Ap4Eac3AccessUnitParser.h"
#include "Ap4Eac3Parser.h"   /* sync word constants and sample rate table */
#include "Ap4Utils.h"

/*----------------------------------------------------------------------
|   local helpers
+---------------------------------------------------------------------*/
namespace {

/* Bounds-checked MSB-first bit reader. Unlike AP4_BitReader it never
   returns zero-filled bits past the end of the frame: a walk that
   overruns the available bytes is a corrupted stream. */
class Eac3BsiReader {
public:
    Eac3BsiReader(const AP4_UI08* data, AP4_Size size) :
        m_Data(data), m_Size(size), m_BitPosition(0), m_Overrun(false) {}

    bool ReadBit(int& value) {
        if (m_BitPosition >= m_Size * 8) {
            m_Overrun = true;
            return false;
        }
        value = (m_Data[m_BitPosition >> 3] >> (7 - (m_BitPosition & 7))) & 0x1;
        ++m_BitPosition;
        return true;
    }

    bool ReadBits(unsigned int bit_count, AP4_UI32& value) {
        value = 0;
        for (unsigned int i = 0; i < bit_count; ++i) {
            int bit = 0;
            if (!ReadBit(bit)) return false;
            value = (value << 1) | (AP4_UI32)bit;
        }
        return true;
    }

    bool SkipBits(unsigned int bit_count) {
        AP4_UI32 unused = 0;
        return ReadBits(bit_count, unused);
    }

    unsigned int GetBitsRead() const { return m_BitPosition; }
    bool         HasOverrun()  const { return m_Overrun; }

private:
    const AP4_UI08* m_Data;
    AP4_Size        m_Size;
    unsigned int    m_BitPosition;
    bool            m_Overrun;
};

/* E-AC-3 chanmap (16 bit) -> EC3SpecificBox chan_loc (9 bit).
   The table follows the channel location assignment of ETSI TS 102 366;
   the base 5.1 positions (L/C/R/Ls/Rs/LFE) are already represented by
   the independent stream's acmod/lfeon and do not contribute to chan_loc. */
struct ChanMapEntry {
    AP4_UI32 chanmap_bit;
    AP4_UI32 chan_loc_bit;
};
const ChanMapEntry CHANMAP_TO_CHANLOC[] = {
    { 0x0400, 0x001 }, /* Lc/Rc pair   -> chan_loc bit 0 */
    { 0x0200, 0x002 }, /* Lrs/Rrs pair -> chan_loc bit 1 */
    { 0x0100, 0x004 }, /* Cs           -> chan_loc bit 2 */
    { 0x0080, 0x008 }, /* Ts           -> chan_loc bit 3 */
    { 0x0040, 0x010 }, /* Lsd/Rsd pair -> chan_loc bit 4 */
    { 0x0020, 0x020 }, /* Lw/Rw pair   -> chan_loc bit 5 */
    { 0x0010, 0x040 }, /* Lvh/Rvh pair -> chan_loc bit 6 */
    { 0x0008, 0x080 }, /* Cvh          -> chan_loc bit 7 */
    { 0x0002, 0x100 }  /* LFE2         -> chan_loc bit 8 */
};

} /* namespace */

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnit::AP4_Eac3AccessUnit
+---------------------------------------------------------------------*/
/* (default constructor is inline in the header) */

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::AP4_Eac3AccessUnitParser
+---------------------------------------------------------------------*/
AP4_Eac3AccessUnitParser::AP4_Eac3AccessUnitParser() :
    m_Eos(false),
    m_Fatal(false),
    m_Drained(false),
    m_StreamStarted(false),
    m_EndianKnown(false),
    m_LittleEndian(false),
    m_RateKnown(false),
    m_TopoKnown(false),
    m_SampleRate(0),
    m_BlocksPerFrame(0),
    m_GroupsPerAu(0),
    m_GroupSeen(0),
    m_AuGroups(0)
{
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::~AP4_Eac3AccessUnitParser
+---------------------------------------------------------------------*/
AP4_Eac3AccessUnitParser::~AP4_Eac3AccessUnitParser()
{
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::Reset
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::Reset()
{
    m_Input.SetDataSize(0);
    m_Eos           = false;
    m_Fatal         = false;
    m_Drained       = false;
    m_StreamStarted = false;
    m_EndianKnown   = false;
    m_LittleEndian  = false;

    m_AuData.SetDataSize(0);
    m_Entries.Clear();
    m_Slots.Clear();

    m_RateKnown      = false;
    m_TopoKnown      = false;
    m_SampleRate     = 0;
    m_BlocksPerFrame = 0;
    m_GroupsPerAu    = 0;
    m_GroupSeen      = 0;
    m_AuGroups       = 0;

    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::Feed
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::Feed(const AP4_UI08* buffer,
                               AP4_Size*       buffer_size,
                               AP4_Flags       flags)
{
    /* the EOS flag is latched, exactly like AP4_Eac3Parser applies it */
    if (flags & AP4_BITSTREAM_FLAG_EOS) {
        m_Eos = true;
    }

    if (m_Fatal) {
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    /* possible shortcut (also used for the EOS-only notification) */
    if (buffer == NULL || buffer_size == NULL || *buffer_size == 0) {
        return AP4_SUCCESS;
    }

    AP4_Size requested = *buffer_size;

    /* The parser does not use the fixed 32 KiB ring of AP4_BitStream:
       the assembling unit can be far larger than 32767 bytes, and the
       receive queue only holds bytes waiting for the next hard frame
       boundary. Grow amortized instead of clamping the feed. */
    if (AP4_FAILED(m_Input.Reserve(m_Input.GetDataSize() + requested))) {
        return AP4_ERROR_OUT_OF_MEMORY;
    }
    if (AP4_FAILED(m_Input.AppendData(buffer, requested))) {
        return AP4_ERROR_OUT_OF_MEMORY;
    }

    /* all bytes were accepted, mirroring the in/out convention */
    *buffer_size = requested;

    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::GetBytesFree
+---------------------------------------------------------------------*/
AP4_Size
AP4_Eac3AccessUnitParser::GetBytesFree()
{
    /* Streaming parser with dynamic bounded assembly buffers; there is no
       32768-byte ring limit (the old 8191 warning string is not a limit
       of this implementation). Callers still clamp reads to their own
       stack buffer size. */
    return 0xFFFFFFFFu;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::ComputeDataRate
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::ComputeDataRate(AP4_Size  sample_bytes,
                                         AP4_UI32  sample_rate,
                                         AP4_UI32& data_rate)
{
    if (sample_bytes == 0 || sample_rate == 0) {
        return AP4_ERROR_INVALID_PARAMETERS;
    }

    /* ceil(sample_bytes * 8 * sample_rate / (1536 * 1000)), evaluated in
       64 bits because the numerator easily exceeds 32 bits. */
    AP4_UI64 numerator   = (AP4_UI64)sample_bytes * 8ULL * (AP4_UI64)sample_rate;
    AP4_UI64 denominator = (AP4_UI64)AP4_EAC3_ACCESS_UNIT_SAMPLE_DURATION * 1000ULL;
    AP4_UI64 rate         = (numerator + denominator - 1) / denominator;

    /* data_rate is a 13-bit field in EC3SpecificBox */
    if (rate > 0x1FFF) {
        return AP4_ERROR_OUT_OF_RANGE;
    }

    data_rate = (AP4_UI32)rate;
    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::MapChanmapToChanLoc
+---------------------------------------------------------------------*/
AP4_UI32
AP4_Eac3AccessUnitParser::MapChanmapToChanLoc(AP4_UI32 chanmap)
{
    AP4_UI32 chan_loc = 0;
    for (unsigned int i = 0; i < sizeof(CHANMAP_TO_CHANLOC) / sizeof(CHANMAP_TO_CHANLOC[0]); ++i) {
        if (chanmap & CHANMAP_TO_CHANLOC[i].chanmap_bit) {
            /* OR keeps a single bit when the same location is advertised
               by several related substreams. */
            chan_loc |= CHANMAP_TO_CHANLOC[i].chan_loc_bit;
        }
    }
    return chan_loc;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::ConsumeInput
+---------------------------------------------------------------------*/
void
AP4_Eac3AccessUnitParser::ConsumeInput(AP4_Size bytes)
{
    AP4_Size remaining = m_Input.GetDataSize() - bytes;
    if (remaining > 0) {
        memmove(m_Input.UseData(), m_Input.GetData() + bytes, remaining);
    }
    m_Input.SetDataSize(remaining);
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::Fail
+---------------------------------------------------------------------*/
void
AP4_Eac3AccessUnitParser::Fail()
{
    m_Fatal = true;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::ResetAssembly
+---------------------------------------------------------------------*/
void
AP4_Eac3AccessUnitParser::ResetAssembly()
{
    m_AuData.SetDataSize(0);
    m_GroupSeen = 0;
    m_AuGroups  = 0;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::FillUnit
+---------------------------------------------------------------------*/
void
AP4_Eac3AccessUnitParser::FillUnit(AP4_Eac3AccessUnit& unit)
{
    /* deep copy so the delivered result is independent of the parser */
    unit.m_Data.SetData(m_AuData.GetData(), m_AuData.GetDataSize());
    unit.m_SubStreams = m_Entries;
    unit.m_SampleRate = m_SampleRate;
    unit.m_Duration   = AP4_EAC3_ACCESS_UNIT_SAMPLE_DURATION;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::SlotMatches
+---------------------------------------------------------------------*/
bool
AP4_Eac3AccessUnitParser::SlotMatches(const SlotInfo& slot, const FrameInfo& info) const
{
    if (slot.m_Independent != (info.m_Strmtyp == 0 ? 1u : 0u)) return false;
    if (slot.m_Id          != info.m_Substreamid)               return false;
    if (slot.m_Fscod       != info.m_Fscod)                     return false;
    if (slot.m_Bsid        != info.m_Bsid)                      return false;
    if (slot.m_Bsmod       != info.m_Bsmod)                     return false;
    if (slot.m_Acmod       != info.m_Acmod)                     return false;
    if (slot.m_Lfeon       != info.m_Lfeon)                     return false;
    if (!slot.m_Independent && slot.m_Chanmap != info.m_Chanmap) return false;
    return true;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::ParseBsi
|
|   Parse the complete BSI of one already-collected sync frame. The walk
|   follows the E-AC-3 syntax (same field order as AP4_Eac3Header) but
|   reads only inside the hard frame boundary and consumes every
|   conditional metadata field according to its condition bits.
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::ParseBsi(const AP4_UI08* frame,
                                  AP4_Size        frame_size,
                                  FrameInfo&      info)
{
    Eac3BsiReader bits(frame, frame_size);
    AP4_UI32 value = 0;
    int      bit   = 0;

    /* sync word (the frame has already been normalized to big endian) */
    if (!bits.ReadBits(16, value) || value != AP4_EAC3_SYNC_WORD_BIG_ENDIAN) {
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    if (!bits.ReadBits(2, info.m_Strmtyp))         return AP4_ERROR_CORRUPTED_BITSTREAM;
    if (!bits.ReadBits(3, info.m_Substreamid))     return AP4_ERROR_CORRUPTED_BITSTREAM;
    if (!bits.ReadBits(11, info.m_Frmsiz))         return AP4_ERROR_CORRUPTED_BITSTREAM;
    info.m_FrameSize = (info.m_Frmsiz + 1) * 2;
    if (info.m_FrameSize != frame_size ||
        info.m_FrameSize > AP4_EAC3_MAX_SYNC_FRAME_SIZE) {
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    /* only independent (0) and dependent (1) streams are supported */
    if (info.m_Strmtyp > 1) {
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    if (!bits.ReadBits(2, info.m_Fscod))           return AP4_ERROR_CORRUPTED_BITSTREAM;
    if (info.m_Fscod > 2) {
        /* fscod == 3 is the unsupported half sample rate */
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    if (!bits.ReadBits(2, info.m_Numblkscod))     return AP4_ERROR_CORRUPTED_BITSTREAM;
    info.m_Blocks = (info.m_Numblkscod == 3) ? 6 : (info.m_Numblkscod + 1);

    if (!bits.ReadBits(3, info.m_Acmod))           return AP4_ERROR_CORRUPTED_BITSTREAM;
    if (!bits.ReadBits(1, info.m_Lfeon))           return AP4_ERROR_CORRUPTED_BITSTREAM;
    if (!bits.ReadBits(5, info.m_Bsid))            return AP4_ERROR_CORRUPTED_BITSTREAM;
    if (info.m_Bsid != 16) {
        /* this production path supports E-AC-3 (bsid=16) only */
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    /* dialnorm */
    if (!bits.ReadBits(5, value))                 return AP4_ERROR_CORRUPTED_BITSTREAM;

    /* compre */
    if (!bits.ReadBit(bit))                        return AP4_ERROR_CORRUPTED_BITSTREAM;
    if (bit) {
        if (!bits.ReadBits(8, value))             return AP4_ERROR_CORRUPTED_BITSTREAM; /* compr */
    }

    if (info.m_Acmod == 0) {
        /* 1+1 dual mono: a second dialnorm / compr pair */
        if (!bits.SkipBits(5))                     return AP4_ERROR_CORRUPTED_BITSTREAM; /* dialnorm2 */
        if (!bits.ReadBit(bit))                    return AP4_ERROR_CORRUPTED_BITSTREAM;
        if (bit) {
            if (!bits.SkipBits(8))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* compr2 */
        }
    }

    if (info.m_Strmtyp == 1) {
        /* dependent streams must carry an explicit channel map */
        if (!bits.ReadBit(bit))                    return AP4_ERROR_CORRUPTED_BITSTREAM;
        info.m_Chanmape = (AP4_UI32)bit;
        if (info.m_Chanmape == 0) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }
        if (!bits.ReadBits(16, info.m_Chanmap))    return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    /* mixing metadata (mixmdate) */
    if (!bits.ReadBit(bit))                        return AP4_ERROR_CORRUPTED_BITSTREAM;
    bool mixmdate = (bit != 0);
    if (mixmdate) {
        if (info.m_Acmod > 2) {
            if (!bits.SkipBits(2))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* dmixmod */
        }
        if ((info.m_Acmod & 0x1) && (info.m_Acmod > 2)) {
            if (!bits.SkipBits(3))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* ltrtcmixlev */
            if (!bits.SkipBits(3))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* lorocmixlev */
        }
        if (info.m_Acmod & 0x4) {
            if (!bits.SkipBits(3))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* ltrtsurmixlev */
            if (!bits.SkipBits(3))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* lorosurmixlev */
        }
        if (info.m_Lfeon) {
            if (!bits.ReadBit(bit))                return AP4_ERROR_CORRUPTED_BITSTREAM; /* lfemixlevcode */
            if (bit) {
                if (!bits.SkipBits(5))             return AP4_ERROR_CORRUPTED_BITSTREAM; /* lfemixlevcod */
            }
        }
        if (info.m_Strmtyp == 0) {
            /* program scale factors */
            if (!bits.ReadBit(bit))                return AP4_ERROR_CORRUPTED_BITSTREAM; /* pgmscle */
            if (bit) {
                if (!bits.SkipBits(6))             return AP4_ERROR_CORRUPTED_BITSTREAM; /* pgmscl */
            }
            if (info.m_Acmod == 0) {
                if (!bits.ReadBit(bit))            return AP4_ERROR_CORRUPTED_BITSTREAM; /* pgmscl2e */
                if (bit) {
                    if (!bits.SkipBits(6))         return AP4_ERROR_CORRUPTED_BITSTREAM; /* pgmscl2 */
                }
            }
            if (!bits.ReadBit(bit))                return AP4_ERROR_CORRUPTED_BITSTREAM; /* extpgmscle */
            if (bit) {
                if (!bits.SkipBits(6))             return AP4_ERROR_CORRUPTED_BITSTREAM; /* extpgmscl */
            }

            AP4_UI32 mixdef = 0;
            if (!bits.ReadBits(2, mixdef))         return AP4_ERROR_CORRUPTED_BITSTREAM;
            if (mixdef == 1) {
                if (!bits.SkipBits(5))             return AP4_ERROR_CORRUPTED_BITSTREAM;
            } else if (mixdef == 2) {
                if (!bits.SkipBits(12))            return AP4_ERROR_CORRUPTED_BITSTREAM;
            } else if (mixdef == 3) {
                AP4_UI32 mixdeflen = 0;
                if (!bits.ReadBits(5, mixdeflen))  return AP4_ERROR_CORRUPTED_BITSTREAM;
                unsigned int mixdefbits = 1; /* the mixdata2e flag itself */
                if (!bits.ReadBit(bit))            return AP4_ERROR_CORRUPTED_BITSTREAM; /* mixdata2e */
                if (bit) {
                    if (!bits.SkipBits(5))         return AP4_ERROR_CORRUPTED_BITSTREAM;
                    mixdefbits += 5;

                    mixdefbits += 1; /* extpgmlscle */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }

                    mixdefbits += 1; /* extpgmcscle */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }

                    mixdefbits += 1; /* extpgmrscle */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }

                    mixdefbits += 1; /* extpgmlsscle */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }

                    mixdefbits += 1; /* extpgmrsscle */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }

                    mixdefbits += 1; /* extpgmlfescle */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }

                    mixdefbits += 1; /* dmixscle */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }

                    mixdefbits += 1; /* addche */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) {
                        mixdefbits += 1;
                        if (!bits.ReadBit(bit))     return AP4_ERROR_CORRUPTED_BITSTREAM; /* extpgmaux1scle */
                        if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }

                        mixdefbits += 1;
                        if (!bits.ReadBit(bit))     return AP4_ERROR_CORRUPTED_BITSTREAM; /* extpgmaux2scle */
                        if (bit) { if (!bits.SkipBits(4)) return AP4_ERROR_CORRUPTED_BITSTREAM; mixdefbits += 4; }
                    }
                }

                mixdefbits += 1; /* mixdata3e */
                if (!bits.ReadBit(bit))            return AP4_ERROR_CORRUPTED_BITSTREAM;
                if (bit) {
                    if (!bits.SkipBits(5))         return AP4_ERROR_CORRUPTED_BITSTREAM; /* spchdat */
                    mixdefbits += 5;

                    mixdefbits += 1; /* addspchdate */
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM;
                    if (bit) {
                        if (!bits.SkipBits(7))     return AP4_ERROR_CORRUPTED_BITSTREAM; /* spchdat1/spchan1att */
                        mixdefbits += 7;

                        mixdefbits += 1; /* addspdat1e */
                        if (!bits.ReadBit(bit))    return AP4_ERROR_CORRUPTED_BITSTREAM;
                        if (bit) {
                            if (!bits.SkipBits(8)) return AP4_ERROR_CORRUPTED_BITSTREAM; /* spchdat2/spchan2att */
                            mixdefbits += 8;
                        }
                    }
                }

                unsigned int region_bits = 8 * (mixdeflen + 2);
                if (region_bits < mixdefbits) {
                    return AP4_ERROR_CORRUPTED_BITSTREAM;
                }
                if (!bits.SkipBits(region_bits - mixdefbits)) {
                    return AP4_ERROR_CORRUPTED_BITSTREAM; /* mixdatafill */
                }
            }

            if (info.m_Acmod < 2) {
                /* mono / dual-mono pan information */
                if (!bits.ReadBit(bit))            return AP4_ERROR_CORRUPTED_BITSTREAM; /* paninfoe */
                if (bit) {
                    if (!bits.SkipBits(8 + 6))     return AP4_ERROR_CORRUPTED_BITSTREAM; /* panmean/paninfo */
                }
                if (info.m_Acmod == 0) {
                    if (!bits.ReadBit(bit))        return AP4_ERROR_CORRUPTED_BITSTREAM; /* paninfo2e */
                    if (bit) {
                        if (!bits.SkipBits(8 + 6)) return AP4_ERROR_CORRUPTED_BITSTREAM;
                    }
                }
            }

            if (!bits.ReadBit(bit))                return AP4_ERROR_CORRUPTED_BITSTREAM; /* frmmixcfginfoe */
            if (bit) {
                if (info.m_Blocks == 1) {
                    if (!bits.SkipBits(5))         return AP4_ERROR_CORRUPTED_BITSTREAM; /* blkmixcfginfo[0] */
                } else {
                    for (unsigned int blk = 0; blk < info.m_Blocks; ++blk) {
                        if (!bits.ReadBit(bit))    return AP4_ERROR_CORRUPTED_BITSTREAM; /* blkmixcfginfoe */
                        if (bit) {
                            if (!bits.SkipBits(5)) return AP4_ERROR_CORRUPTED_BITSTREAM;
                        }
                    }
                }
            }
        } /* if (strmtyp == 0) */
    } /* if (mixmdate) */

    /* information metadata (infomdate) */
    if (!bits.ReadBit(bit))                        return AP4_ERROR_CORRUPTED_BITSTREAM;
    bool infomdate = (bit != 0);
    if (infomdate) {
        if (!bits.ReadBits(3, info.m_Bsmod))       return AP4_ERROR_CORRUPTED_BITSTREAM;
        if (!bits.ReadBit(bit))                    return AP4_ERROR_CORRUPTED_BITSTREAM; /* copyrightb */
        if (!bits.ReadBit(bit))                    return AP4_ERROR_CORRUPTED_BITSTREAM; /* origbs */

        if (info.m_Acmod == 2) {
            if (!bits.SkipBits(4))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* dsurmod/dheadphonmod */
        }
        if (info.m_Acmod >= 6) {
            if (!bits.SkipBits(2))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* dsurexmod */
        }
        if (!bits.ReadBit(bit))                    return AP4_ERROR_CORRUPTED_BITSTREAM; /* audprodie */
        if (bit) {
            if (!bits.SkipBits(8))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* mixlevel/roomtyp/adconvtyp */
        }
        if (info.m_Acmod == 0) {
            if (!bits.ReadBit(bit))                return AP4_ERROR_CORRUPTED_BITSTREAM; /* audprodi2e */
            if (bit) {
                if (!bits.SkipBits(8))             return AP4_ERROR_CORRUPTED_BITSTREAM;
            }
        }
        if (info.m_Fscod < 3) {
            if (!bits.SkipBits(1))                 return AP4_ERROR_CORRUPTED_BITSTREAM; /* sourcefscod */
        }
    } else {
        info.m_Bsmod = 0;
    }

    /* converter sync flag (only for independent streams with 1/2/3 blocks) */
    if (info.m_Strmtyp == 0 && info.m_Numblkscod != 3) {
        if (!bits.SkipBits(1))                     return AP4_ERROR_CORRUPTED_BITSTREAM; /* convsync */
    }

    /* strmtyp == 2 (AC-3 converted stream) is not part of the supported
       broadcast program structure; the value was rejected above. */

    /* additional BSI (up to 64 bytes) */
    if (!bits.ReadBit(bit))                        return AP4_ERROR_CORRUPTED_BITSTREAM; /* addbsie */
    if (bit) {
        AP4_UI32 addbsil = 0;
        if (!bits.ReadBits(6, addbsil))            return AP4_ERROR_CORRUPTED_BITSTREAM;
        AP4_UI32 addbsi_bytes = addbsil + 1;       /* 1..64 */
        if (addbsi_bytes > 64) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }
        if (!bits.SkipBits(8 * addbsi_bytes))      return AP4_ERROR_CORRUPTED_BITSTREAM; /* addbsi */
    }

    if (bits.HasOverrun()) {
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::ExtractNextFrame
|
|   Collect exactly one sync frame using its own frmsiz hard boundary.
|   Returns AP4_ERROR_NOT_ENOUGH_DATA when a complete frame is not yet
|   available (the caller may feed more bytes or signal EOS).
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::ExtractNextFrame(AP4_DataBuffer& frame, FrameInfo& info)
{
    for (;;) {
        AP4_Size     avail = m_Input.GetDataSize();
        const AP4_UI08* p  = m_Input.GetData();

        if (avail < 2) {
            return AP4_ERROR_NOT_ENOUGH_DATA;
        }

        unsigned sync16 = ((unsigned)p[0] << 8) | (unsigned)p[1];
        bool big_endian    = (sync16 == AP4_EAC3_SYNC_WORD_BIG_ENDIAN);
        bool little_endian = (sync16 == AP4_EAC3_SYNC_WORD_LITTLE_ENDIAN);

        if (!big_endian && !little_endian) {
            if (m_StreamStarted) {
                /* after a hard frame boundary the next bytes must start
                   with a sync word; anything else is a broken stream */
                return AP4_ERROR_CORRUPTED_BITSTREAM;
            }

            /* locate the first sync word at the start of the stream */
            AP4_Size off = 0;
            bool found = false;
            while (off + 1 < avail) {
                unsigned s = ((unsigned)p[off] << 8) | (unsigned)p[off + 1];
                if (s == AP4_EAC3_SYNC_WORD_BIG_ENDIAN ||
                    s == AP4_EAC3_SYNC_WORD_LITTLE_ENDIAN) {
                    found = true;
                    break;
                }
                ++off;
            }
            if (!found) {
                return AP4_ERROR_NOT_ENOUGH_DATA;
            }
            ConsumeInput(off); /* discard pre-sync garbage */
            continue;
        }

        /* the whole stream must use one byte order */
        if (!m_EndianKnown) {
            m_EndianKnown  = true;
            m_LittleEndian = little_endian;
        } else if (m_LittleEndian != little_endian) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }

        /* frmsiz sits in bits 21..31 of the normalized header */
        if (avail < 4) {
            return AP4_ERROR_NOT_ENOUGH_DATA;
        }
        AP4_UI08 byte2 = m_LittleEndian ? p[3] : p[2];
        AP4_UI08 byte3 = m_LittleEndian ? p[2] : p[3];
        unsigned frmsiz = ((unsigned)(byte2 & 0x07) << 8) | (unsigned)byte3;
        AP4_Size frame_size = (AP4_Size)(frmsiz + 1) * 2;
        if (frame_size == 0 || frame_size > AP4_EAC3_MAX_SYNC_FRAME_SIZE) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }
        if (avail < frame_size) {
            /* wait for the rest of this frame, even across a long BSI */
            return AP4_ERROR_NOT_ENOUGH_DATA;
        }

        /* take the frame bytes at its hard boundary */
        if (AP4_FAILED(frame.SetData(p, frame_size))) {
            return AP4_ERROR_OUT_OF_MEMORY;
        }
        ConsumeInput(frame_size);

        /* normalize little-endian (word-swapped) streams to big endian */
        if (m_LittleEndian) {
            AP4_ByteSwap16(frame.UseData(), frame_size);
        }

        AP4_Result result = ParseBsi(frame.GetData(), frame_size, info);
        if (AP4_FAILED(result)) {
            return result;
        }

        m_StreamStarted = true;
        return AP4_SUCCESS;
    }
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::CloseCurrentGroup
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::CloseCurrentGroup()
{
    if (m_GroupSeen == 0) {
        return AP4_SUCCESS;
    }

    if (m_TopoKnown) {
        /* every slot of the established time group must be present */
        if (m_GroupSeen != m_Slots.ItemCount()) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }
    } else {
        /* the first group defines the fixed program topology */
        unsigned int independent_slots = 0;
        for (unsigned int i = 0; i < m_Slots.ItemCount(); ++i) {
            if (m_Slots[i].m_Independent) ++independent_slots;
        }
        if (independent_slots != m_Entries.ItemCount()) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }
        m_TopoKnown = true;
    }

    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::StartGroupFrame
|
|   Accept the I0 frame that opens a new time group.
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::StartGroupFrame(const FrameInfo& info,
                                         const AP4_UI08* bytes)
{
    if (!m_TopoKnown || m_Slots.ItemCount() == 0 || !SlotMatches(m_Slots[0], info)) {
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    if (AP4_FAILED(m_AuData.AppendData(bytes, info.m_FrameSize))) {
        return AP4_ERROR_OUT_OF_MEMORY;
    }
    m_GroupSeen = 1;
    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::AddGroupFrame
|
|   Accept a frame inside the current time group (including the very
|   first frame of the stream, which must be I0).
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::AddGroupFrame(const FrameInfo& info,
                                        const AP4_UI08* bytes)
{
    /* first frame of the stream: must be independent substream I0 */
    if (m_GroupSeen == 0) {
        if (info.m_Strmtyp != 0 || info.m_Substreamid != 0) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }

        AP4_Dec3Atom::SubStream entry;
        entry.fscod       = info.m_Fscod;
        entry.bsid        = info.m_Bsid;
        entry.bsmod       = info.m_Bsmod;
        entry.acmod       = info.m_Acmod;
        entry.lfeon       = info.m_Lfeon;
        entry.num_dep_sub = 0;
        entry.chan_loc    = 0;
        if (AP4_FAILED(m_Entries.Append(entry))) {
            return AP4_ERROR_OUT_OF_MEMORY;
        }

        SlotInfo slot;
        slot.m_Independent = 1;
        slot.m_Id          = 0;
        slot.m_Parent      = 0;
        slot.m_Fscod       = info.m_Fscod;
        slot.m_Bsid        = info.m_Bsid;
        slot.m_Bsmod       = info.m_Bsmod;
        slot.m_Acmod       = info.m_Acmod;
        slot.m_Lfeon       = info.m_Lfeon;
        slot.m_Chanmap     = 0;
        if (AP4_FAILED(m_Slots.Append(slot))) {
            return AP4_ERROR_OUT_OF_MEMORY;
        }

        if (AP4_FAILED(m_AuData.AppendData(bytes, info.m_FrameSize))) {
            return AP4_ERROR_OUT_OF_MEMORY;
        }
        m_GroupSeen = 1;
        return AP4_SUCCESS;
    }

    if (m_TopoKnown) {
        /* later groups must repeat the frozen topology slot for slot */
        if (m_GroupSeen >= m_Slots.ItemCount() || !SlotMatches(m_Slots[m_GroupSeen], info)) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }
    } else {
        /* still inside the first group: learn the topology in wire order */
        if (info.m_Strmtyp == 1) {
            /* dependent stream following its parent independent stream */
            if (m_Entries.ItemCount() == 0) {
                return AP4_ERROR_CORRUPTED_BITSTREAM; /* related without parent */
            }
            unsigned int parent = m_Entries.ItemCount() - 1;
            unsigned int expected_id = m_Entries[parent].num_dep_sub;
            if (expected_id >= AP4_EAC3_MAX_DEPENDENT_SUBSTREAMS ||
                info.m_Substreamid != expected_id) {
                return AP4_ERROR_CORRUPTED_BITSTREAM; /* duplicate / skipped related id */
            }
            if (info.m_Chanmape != 1) {
                return AP4_ERROR_CORRUPTED_BITSTREAM;
            }

            m_Entries[parent].num_dep_sub = expected_id + 1;
            m_Entries[parent].chan_loc    |= MapChanmapToChanLoc(info.m_Chanmap);

            SlotInfo slot;
            slot.m_Independent = 0;
            slot.m_Id          = info.m_Substreamid;
            slot.m_Parent      = parent;
            slot.m_Fscod       = info.m_Fscod;
            slot.m_Bsid        = info.m_Bsid;
            slot.m_Bsmod       = info.m_Bsmod;
            slot.m_Acmod       = info.m_Acmod;
            slot.m_Lfeon       = info.m_Lfeon;
            slot.m_Chanmap     = info.m_Chanmap;
            if (AP4_FAILED(m_Slots.Append(slot))) {
                return AP4_ERROR_OUT_OF_MEMORY;
            }
        } else {
            /* another independent program; ids are consecutive from I0 */
            unsigned int expected_id = m_Entries.ItemCount();
            if (expected_id >= AP4_EAC3_MAX_INDEPENDENT_SUBSTREAMS ||
                info.m_Substreamid != expected_id) {
                return AP4_ERROR_CORRUPTED_BITSTREAM; /* duplicate / skipped program id */
            }

            AP4_Dec3Atom::SubStream entry;
            entry.fscod       = info.m_Fscod;
            entry.bsid        = info.m_Bsid;
            entry.bsmod       = info.m_Bsmod;
            entry.acmod       = info.m_Acmod;
            entry.lfeon       = info.m_Lfeon;
            entry.num_dep_sub = 0;
            entry.chan_loc    = 0;
            if (AP4_FAILED(m_Entries.Append(entry))) {
                return AP4_ERROR_OUT_OF_MEMORY;
            }

            SlotInfo slot;
            slot.m_Independent = 1;
            slot.m_Id          = info.m_Substreamid;
            slot.m_Parent      = expected_id;
            slot.m_Fscod       = info.m_Fscod;
            slot.m_Bsid        = info.m_Bsid;
            slot.m_Bsmod       = info.m_Bsmod;
            slot.m_Acmod       = info.m_Acmod;
            slot.m_Lfeon       = info.m_Lfeon;
            slot.m_Chanmap     = 0;
            if (AP4_FAILED(m_Slots.Append(slot))) {
                return AP4_ERROR_OUT_OF_MEMORY;
            }
        }
    }

    if (AP4_FAILED(m_AuData.AppendData(bytes, info.m_FrameSize))) {
        return AP4_ERROR_OUT_OF_MEMORY;
    }
    ++m_GroupSeen;
    return AP4_SUCCESS;
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::AcceptFrame
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::AcceptFrame(const FrameInfo& info,
                                     const AP4_UI08* bytes,
                                     AP4_Eac3AccessUnit& unit,
                                     bool& unit_ready)
{
    unit_ready = false;

    /* all substreams of the whole stream share sample rate and block
       count; fscod was validated to 0..2 so the table index is safe */
    AP4_UI32 sample_rate = EAC3_SAMPLE_RATE_ARY[info.m_Fscod];
    if (!m_RateKnown) {
        m_RateKnown      = true;
        m_SampleRate     = sample_rate;
        m_BlocksPerFrame = info.m_Blocks;
        /* number of time groups (one frame per substream each) needed to
           accumulate the mandatory six audio blocks */
        m_GroupsPerAu    = AP4_EAC3_BLOCKS_PER_ACCESS_UNIT / info.m_Blocks;
    } else if (m_SampleRate != sample_rate || m_BlocksPerFrame != info.m_Blocks) {
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }

    /* An I0 frame while a group is already open marks the boundary of
       the previous time group and opens the next one. This is the
       confirmation that lets a full unit be delivered even though the
       I0 of the next group is already in hand. */
    bool is_i0 = (info.m_Strmtyp == 0 && info.m_Substreamid == 0);
    if (is_i0 && m_GroupSeen > 0) {
        AP4_Result result = CloseCurrentGroup();
        if (AP4_FAILED(result)) return result;

        ++m_AuGroups;
        if (m_AuGroups > m_GroupsPerAu) {
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }

        if (m_AuGroups == m_GroupsPerAu) {
            /* exactly six blocks per substream: deliver the unit built
               from the closed groups, then start the next unit with the
               boundary I0 frame */
            FillUnit(unit);
            unit_ready = true;
            ResetAssembly();
        }

        return StartGroupFrame(info, bytes);
    }

    return AddGroupFrame(info, bytes);
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::Pump
|
|   Extract and accept every complete frame currently queued, stopping
|   as soon as one access unit has been delivered.
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::Pump(AP4_Eac3AccessUnit& unit, bool& unit_ready)
{
    unit_ready = false;

    for (;;) {
        AP4_DataBuffer frame;
        FrameInfo      info;

        AP4_Result result = ExtractNextFrame(frame, info);
        if (result == AP4_ERROR_NOT_ENOUGH_DATA) {
            return AP4_SUCCESS; /* blocked on more input */
        }
        if (AP4_FAILED(result)) {
            return result;
        }

        result = AcceptFrame(info, frame.GetData(), unit, unit_ready);
        if (AP4_FAILED(result)) {
            return result;
        }
        if (unit_ready) {
            return AP4_SUCCESS;
        }
    }
}

/*----------------------------------------------------------------------
|   AP4_Eac3AccessUnitParser::FindAccessUnit
+---------------------------------------------------------------------*/
AP4_Result
AP4_Eac3AccessUnitParser::FindAccessUnit(AP4_Eac3AccessUnit& unit)
{
    if (m_Fatal) {
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }
    if (m_Drained) {
        return AP4_ERROR_EOS;
    }

    bool unit_ready = false;
    AP4_Result result = Pump(unit, unit_ready);
    if (AP4_FAILED(result)) {
        Fail();
        return AP4_ERROR_CORRUPTED_BITSTREAM;
    }
    if (unit_ready) {
        return AP4_SUCCESS;
    }

    if (m_Eos) {
        /* bytes left that could not form a complete frame: residual frame */
        if (m_Input.GetDataSize() > 0) {
            Fail();
            return AP4_ERROR_CORRUPTED_BITSTREAM;
        }

        /* EOS confirms the boundary of the last open time group */
        if (m_GroupSeen > 0) {
            result = CloseCurrentGroup();
            if (AP4_FAILED(result)) {
                Fail();
                return AP4_ERROR_CORRUPTED_BITSTREAM;
            }
            ++m_AuGroups;
            if (m_AuGroups != m_GroupsPerAu) {
                /* fewer than six blocks accumulated */
                Fail();
                return AP4_ERROR_CORRUPTED_BITSTREAM;
            }

            FillUnit(unit);
            m_Drained = true;
            return AP4_SUCCESS;
        }

        /* clean drain with no pending group */
        m_Drained = true;
        return AP4_ERROR_EOS;
    }

    return AP4_ERROR_NOT_ENOUGH_DATA;
}
