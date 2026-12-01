/*****************************************************************
|
|    AP4 - dec3 Atoms
|
|    Copyright 2002-2008 Axiomatic Systems, LLC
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
#include "Ap4Dec3Atom.h"
#include "Ap4AtomFactory.h"
#include "Ap4Utils.h"
#include "Ap4Types.h"

/*----------------------------------------------------------------------
|   dynamic cast support
+---------------------------------------------------------------------*/
AP4_DEFINE_DYNAMIC_CAST_ANCHOR(AP4_Dec3Atom)

/*----------------------------------------------------------------------
|   BuildDec3RawBytes
|
|   Encode the EC3SpecificBox payload: 13-bit data_rate, 3-bit
|   num_ind_sub (independent entry count minus one) followed by one
|   entry per independent substream.
+---------------------------------------------------------------------*/
static AP4_Result
BuildDec3RawBytes(AP4_UI32                        data_rate,
                  const AP4_Array<AP4_Dec3Atom::SubStream>& substreams,
                  unsigned int                    complexity_index_type_a,
                  AP4_DataBuffer&                 raw_bytes)
{
    unsigned int count = substreams.ItemCount();
    if (count == 0 || count > 8) {
        return AP4_ERROR_INVALID_PARAMETERS;
    }
    if (data_rate > 0x1FFF) {
        return AP4_ERROR_OUT_OF_RANGE;
    }

    AP4_BitWriter bits(128);
    bits.Write(data_rate, 13);
    bits.Write(count - 1, 3);              /* num_ind_sub = count - 1 */
    for (unsigned int idx = 0; idx < count; idx++) {
        const AP4_Dec3Atom::SubStream& substream = substreams[idx];
        bits.Write(substream.fscod, 2);
        bits.Write(substream.bsid, 5);
        bits.Write(0, 1);                   // reserved
        bits.Write(0, 1);                   // asvc is always 0
        bits.Write(substream.bsmod, 3);
        bits.Write(substream.acmod, 3);
        bits.Write(substream.lfeon, 1);
        bits.Write(0, 3);                   // reserved
        bits.Write(substream.num_dep_sub, 4);
        if (substream.num_dep_sub > 0) {
            bits.Write(substream.chan_loc, 9);
        } else {
            bits.Write(0, 1);               // reserved
        }
    }
    if (complexity_index_type_a) {
        bits.Write(1, 8);
        bits.Write(complexity_index_type_a, 8);
    }

    unsigned int bit_count  = bits.GetBitCount();
    unsigned int byte_count = (bit_count + 7) / 8;
    AP4_Result result = raw_bytes.SetData(bits.GetData(), byte_count);
    if (AP4_FAILED(result)) return result;
    return AP4_SUCCESS;
}


/*----------------------------------------------------------------------
|   AP4_Dec3Atom::Create
+---------------------------------------------------------------------*/
AP4_Dec3Atom* 
AP4_Dec3Atom::Create(AP4_Size size, AP4_ByteStream& stream)
{
    // read the raw bytes in a buffer
    unsigned int payload_size = size-AP4_ATOM_HEADER_SIZE;
    AP4_DataBuffer payload_data(payload_size);
    AP4_Result result = stream.Read(payload_data.UseData(), payload_size);
    if (AP4_FAILED(result)) return NULL;
    
    // create the atom from the raw bytes
    const AP4_UI08* payload = payload_data.GetData();
    return new AP4_Dec3Atom(size, payload);
}

/*----------------------------------------------------------------------
|   AP4_Dec3Atom::AP4_Dec3Atom
+---------------------------------------------------------------------*/
AP4_Dec3Atom::AP4_Dec3Atom(const AP4_Dec3Atom& other):
    AP4_Atom(AP4_ATOM_TYPE_DEC3, other.m_Size32), 
    m_DataRate(other.m_DataRate),
    m_FlagEC3ExtensionTypeA(other.m_FlagEC3ExtensionTypeA),
    m_ComplexityIndexTypeA(other.m_ComplexityIndexTypeA),
    m_SubStreams(other.m_SubStreams),
    m_RawBytes(other.m_RawBytes)
{
}

/*----------------------------------------------------------------------
|   AP4_Dec3Atom::AP4_Dec3Atom
+---------------------------------------------------------------------*/
AP4_Dec3Atom::AP4_Dec3Atom():
    AP4_Atom(AP4_ATOM_TYPE_DEC3, AP4_ATOM_HEADER_SIZE), 
    m_DataRate(0),
    m_FlagEC3ExtensionTypeA(0),
    m_ComplexityIndexTypeA(0)
{
    m_SubStreams.Append(SubStream());
}

/*----------------------------------------------------------------------
|   AP4_Dec3Atom::AP4_Dec3Atom (legacy single-entry constructor)
+---------------------------------------------------------------------*/
AP4_Dec3Atom::AP4_Dec3Atom(AP4_UI32 au_size, const SubStream* substream, const unsigned int complexity_index_type_a):
    AP4_Atom(AP4_ATOM_TYPE_DEC3, AP4_ATOM_HEADER_SIZE),
    m_DataRate(au_size / 4),
    m_FlagEC3ExtensionTypeA(complexity_index_type_a ? 1 : 0),
    m_ComplexityIndexTypeA(complexity_index_type_a)
{
    /* The legacy path describes one independent substream with
       num_ind_sub = 0; keep its historical data_rate heuristic. */
    AP4_Array<SubStream> entries;
    entries.Append(substream ? *substream : SubStream());
    m_SubStreams = entries;

    BuildDec3RawBytes(m_DataRate, entries, complexity_index_type_a, m_RawBytes);
    m_Size32 += m_RawBytes.GetDataSize();
}

/*----------------------------------------------------------------------
|   AP4_Dec3Atom::AP4_Dec3Atom (aggregated multi-entry constructor)
+---------------------------------------------------------------------*/
AP4_Dec3Atom::AP4_Dec3Atom(AP4_UI32                        data_rate,
                           const AP4_Array<SubStream>&     substreams,
                           unsigned int                    complexity_index_type_a):
    AP4_Atom(AP4_ATOM_TYPE_DEC3, AP4_ATOM_HEADER_SIZE),
    m_DataRate(data_rate),
    m_FlagEC3ExtensionTypeA(complexity_index_type_a ? 1 : 0),
    m_ComplexityIndexTypeA(complexity_index_type_a)
{
    m_SubStreams = substreams;
    BuildDec3RawBytes(data_rate, substreams, complexity_index_type_a, m_RawBytes);
    m_Size32 += m_RawBytes.GetDataSize();
}

/*----------------------------------------------------------------------
|   AP4_Dec3Atom::AP4_Dec3Atom
+---------------------------------------------------------------------*/
AP4_Dec3Atom::AP4_Dec3Atom(AP4_UI32 size, const AP4_UI08* payload) :
    AP4_Atom(AP4_ATOM_TYPE_DEC3, size),
    m_DataRate(0), 
    m_FlagEC3ExtensionTypeA(0), 
    m_ComplexityIndexTypeA(0)
{
    // make a copy of our configuration bytes
    unsigned int payload_size = size-AP4_ATOM_HEADER_SIZE;
    m_RawBytes.SetData(payload, payload_size);

    // sanity check
    if (payload_size < 2) return;
    
    // parse the payload
    m_DataRate = (payload[0]<<5)|(payload[1]>>3);
    unsigned int substream_count = 1+(payload[1]&7);
    payload      += 2;
    payload_size -= 2;
    m_SubStreams.SetItemCount(substream_count);
    for (unsigned int i=0; i<substream_count; i++) {
        /* every entry has at least the 24-bit fixed prefix */
        if (payload_size < 3) {
            continue;
        }
        m_SubStreams[i].fscod       = (payload[0]>>6) & 0x3;
        m_SubStreams[i].bsid        = (payload[0]>>1) & 0x1F;
        m_SubStreams[i].bsmod       = (payload[1]>>4) & 0x7;
        m_SubStreams[i].acmod       = (payload[1]>>1) & 0x7;
        m_SubStreams[i].lfeon       = (payload[1]   ) & 0x1;
        m_SubStreams[i].num_dep_sub = (payload[2]>>1) & 0xF;
        if (m_SubStreams[i].num_dep_sub) {
            if (payload_size < 4) {
                m_SubStreams[i].chan_loc = 0;
                break;
            }
            /* chan_loc is the 9-bit field at the end of the 32-bit entry */
            m_SubStreams[i].chan_loc = ((payload[2] & 0x01) << 8) | payload[3];
            payload      += 4;
            payload_size -= 4;
        } else {
            m_SubStreams[i].chan_loc = 0;
            payload      += 3;
            payload_size -= 3;
        }
    }
    // DD+/Atmos type A extension (optional trailing 2 bytes)
    if (payload_size >= 2) {
        m_FlagEC3ExtensionTypeA = payload[0] & 0x1;
        m_ComplexityIndexTypeA  = payload[1];
        payload      += 2;
        payload_size -= 2;
    }
}

/*----------------------------------------------------------------------
|   AP4_Dec3Atom::WriteFields
+---------------------------------------------------------------------*/
AP4_Result
AP4_Dec3Atom::WriteFields(AP4_ByteStream& stream)
{
    return stream.Write(m_RawBytes.GetData(), m_RawBytes.GetDataSize());
}

/*----------------------------------------------------------------------
|   AP4_Dec3Atom::InspectFields
+---------------------------------------------------------------------*/
AP4_Result
AP4_Dec3Atom::InspectFields(AP4_AtomInspector& inspector)
{
    inspector.AddField("data_rate", m_DataRate);
    inspector.AddField("complexity_index_type_a", m_ComplexityIndexTypeA);
    for (unsigned int i=0; i<m_SubStreams.ItemCount(); i++) {
        char name[16];
        char value[256];
        AP4_FormatString(name, sizeof(name), "[%02d]", i);
        AP4_FormatString(value, sizeof(value),
                         "fscod=%d, bsid=%d, bsmod=%d, acmod=%d, lfeon=%d, num_dep_sub=%d, chan_loc=%d",
                         m_SubStreams[i].fscod,
                         m_SubStreams[i].bsid,
                         m_SubStreams[i].bsmod,
                         m_SubStreams[i].acmod,
                         m_SubStreams[i].lfeon,
                         m_SubStreams[i].num_dep_sub,
                         m_SubStreams[i].chan_loc);
        inspector.AddField(name, value);
    }
    return AP4_SUCCESS;
}
