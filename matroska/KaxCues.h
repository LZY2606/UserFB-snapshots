/****************************************************************************
** libmatroska : parse Matroska files, see http://www.matroska.org/
**
** <file/class description>
**
** Copyright (C) 2002-2010 Steve Lhomme.  All rights reserved.
**
** This file is part of libmatroska.
**
** This library is free software; you can redistribute it and/or
** modify it under the terms of the GNU Lesser General Public
** License as published by the Free Software Foundation; either
** version 2.1 of the License, or (at your option) any later version.
**
** This library is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
** Lesser General Public License for more details.
**
** You should have received a copy of the GNU Lesser General Public
** License along with this library; if not, write to the Free Software
** Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
**
** See http://www.gnu.org/licenses/lgpl-2.1.html for LGPL licensing information.**
** Contact license@matroska.org if any conditions of this licensing are
** not clear to you.
**
**********************************************************************/

/*!
  \file
  \version \$Id: KaxCues.h,v 1.7 2004/04/14 23:26:17 robux4 Exp $
  \author Steve Lhomme     <robux4 @ users.sf.net>
*/
#ifndef LIBMATROSKA_CUES_H
#define LIBMATROSKA_CUES_H

#include <vector>

#include "matroska/KaxTypes.h"
#include "ebml/EbmlMaster.h"
#include "matroska/KaxBlock.h"

using namespace libebml;

namespace libmatroska {

class KaxCuePoint;
class KaxCueTrackPositions;
class KaxCluster;
class KaxBlockGroup;

DECLARE_MKX_MASTER(KaxCues)
  public:
    ~KaxCues() override;

    //bool AddBlockGroup(const KaxBlockGroup & BlockReference); // deprecated
    bool AddBlockBlob(const KaxBlockBlob & BlockReference);

    /*!
      \brief Enable per-track CodecState inheritance tracking.

      When enabled, every rendered BlockGroup (indexed or not) updates the
      CodecState in effect for its track, and every selected block gets a
      CueCodecState pointing at the state element active at its physical
      position. CueBlockNumber is filled with the 1 based physical position
      of the block in its Cluster.

      It can only be configured before the first AddBlockBlob() call and
      before the first associated KaxCluster::Render() call. \a enabled set
      to false keeps (or restores) the legacy behaviour. The method returns
      false and leaves the previous mode untouched when the configuration
      comes too late or tries to switch an enabled instance back off.
    */
    bool SetCodecStateTracking(bool enabled);
    bool CodecStateTracking() const { return bCodecStateTracking; }

    /*!
      \brief Indicate that the position for this Block is set
    */
    void PositionSet(const KaxBlockGroup & BlockReference);
    void PositionSet(const KaxBlockBlob & BlockReference);

    /*!
      \brief Notification sent by KaxCluster::Render() after a Cluster has
      been written successfully. In tracking mode the physical block order,
      the per-track CodecState anchors and all the generated CuePoint
      elements are (re)built from the source objects.
    */
    void NotifyClusterRendered(const KaxCluster & aCluster);

    /*!
      \brief override to sort by timecode/track
    */
    filepos_t Render(IOCallback & output, bool bSaveDefault = false) {
      Sort();
      return EbmlMaster::Render(output, bSaveDefault);
    }

    uint64 GetTimecodePosition(uint64 aTimecode) const;
    const KaxCuePoint * GetTimecodePoint(uint64 aTimecode) const;

    /*!
      \brief Find the decode position of a track for a given timecode.

      \param aTimecode timecode in nanoseconds, as used by GetTimecodePoint()
      \param aTrack    track number to look for

      Only uses the CuePoint elements already read in this KaxCues. Among the
      positions of the requested track whose CueTime is not later than the
      requested timecode, the latest one is returned; on equal timecodes the
      position with the earliest physical media position wins. The returned
      KaxCueTrackPositions carries its (possibly omitted, i.e. default 0)
      CueCodecState. Returns nullptr when there is no earlier position.
    */
    const KaxCueTrackPositions * GetDecodePosition(uint64 aTimecode, uint64 aTrack) const;

    void SetGlobalTimecodeScale(uint64 aGlobalTimecodeScale) {
      mGlobalTimecodeScale = aGlobalTimecodeScale;
      bGlobalTimecodeScaleIsSet = true;
    }
    uint64 GlobalTimecodeScale() const {
      assert(bGlobalTimecodeScaleIsSet);
      return mGlobalTimecodeScale;
    }

  protected:
    /// One physical block (SimpleBlock or BlockGroup, laced groups count once)
    struct TrackingBlock {
      const EbmlElement * BlockKey{nullptr};  ///< KaxBlockGroup or KaxSimpleBlock object
      const KaxBlockGroup * Group{nullptr};   ///< set when BlockKey is a KaxBlockGroup
      uint32 TrackNumber{0};
      uint64 BlockNumber{0};                  ///< 1 based physical index inside the Cluster
      bool HasOwnState{false};
    };
    struct TrackingCluster {
      const KaxCluster * Cluster{nullptr};
      std::vector<TrackingBlock> Blocks;
    };

    void LockTrackingConfig() { bTrackingConfigLocked = true; }
    void RebuildTrackingCues();

    std::vector<const KaxBlockBlob *> myTempReferences;
    bool   bGlobalTimecodeScaleIsSet{false};
    uint64 mGlobalTimecodeScale{0};
    bool   bCodecStateTracking{false};
    bool   bTrackingConfigLocked{false};
    std::vector<TrackingCluster> myTrackingClusters;
};

} // namespace libmatroska

#endif // LIBMATROSKA_CUES_H
