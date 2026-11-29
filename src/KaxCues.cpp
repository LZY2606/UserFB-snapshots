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
  \version \$Id: KaxCues.cpp 1265 2007-01-14 17:20:35Z mosu $
  \author Steve Lhomme     <robux4 @ users.sf.net>
*/
#include <cassert>
#include <algorithm>
#include <map>
#include <utility>

#include "matroska/KaxCues.h"
#include "matroska/KaxCuesData.h"
#include "matroska/KaxContexts.h"
#include "ebml/EbmlStream.h"
#include "matroska/KaxDefines.h"
#include "matroska/KaxCluster.h"
#include "matroska/KaxSegment.h"
#include "matroska/KaxSemantic.h"

// sub elements
namespace libmatroska {

KaxCues::~KaxCues()
{
  // in tracking mode the registered references are kept for the whole
  // muxing session, only the legacy mode consumes them on PositionSet()
  assert(bCodecStateTracking || myTempReferences.empty());
}
/* deprecated and wrong
bool KaxCues::AddBlockGroup(const KaxBlockGroup & BlockRef)
{
  // Do not add the element if it's already present.
  std::vector<const KaxBlockBlob *>::iterator ListIdx;
  KaxBlockBlob *BlockReference = new KaxBlockBlob(BLOCK_BLOB_NO_SIMPLE);
  BlockReference->SetBlockGroup(*const_cast<KaxBlockGroup*>(&BlockRef));

  for (ListIdx = myTempReferences.begin(); ListIdx != myTempReferences.end(); ListIdx++)
    if (&(KaxBlockGroup&)*ListIdx == &BlockRef) {
      delete BlockReference;
      return true;
    }

  myTempReferences.push_back(BlockReference);
  return true;
}
*/
bool KaxCues::SetCodecStateTracking(bool enabled)
{
  // once a block has been registered or a Cluster rendered, the mode is
  // frozen: switching later could not rebuild the history of past clusters
  if (bTrackingConfigLocked && enabled != bCodecStateTracking)
    return false;

  bCodecStateTracking = enabled;
  return true;
}

bool KaxCues::AddBlockBlob(const KaxBlockBlob & BlockReference)
{
  LockTrackingConfig();

  // Do not add the element if it's already present.
  const auto& pr = myTempReferences;
  const bool present = std::find(pr.begin(), pr.end(), &BlockReference) != pr.end();
  if (present) {
    return true;
  }

  myTempReferences.push_back(&BlockReference);
  return true;
}

void KaxCues::PositionSet(const KaxBlockBlob & BlockReference)
{
  if (bCodecStateTracking)
    return; // tracking mode is driven by NotifyClusterRendered()

  // look for the element in the temporary references
  const auto& pr = myTempReferences;
  auto it = std::find(pr.begin(), pr.end(), &BlockReference);

  if (it != pr.end()) {
    // found, now add the element to the entry list
    auto & NewPoint = AddNewChild<KaxCuePoint>(*this);
    NewPoint.PositionSet(BlockReference, GlobalTimecodeScale());
    myTempReferences.erase(it);
  }
}

void KaxCues::PositionSet(const KaxBlockGroup & BlockRef)
{
  if (bCodecStateTracking)
    return; // tracking mode is driven by NotifyClusterRendered()

  // look for the element in the temporary references
  auto it = std::find_if(myTempReferences.begin(), myTempReferences.end(),
    [&](const KaxBlockBlob *myTempReference)
      { const KaxInternalBlock &refTmp = *myTempReference;
        return refTmp.GlobalTimecode() == BlockRef.GlobalTimecode()
            && refTmp.TrackNum() == BlockRef.TrackNumber(); });

  if(it != myTempReferences.end()) {
    // found, now add the element to the entry list
    auto & NewPoint = AddNewChild<KaxCuePoint>(*this);
    NewPoint.PositionSet(**it, GlobalTimecodeScale());
    myTempReferences.erase(it);
  }
}

/*!
  \brief identity of the physical block carried by a registered blob
*/
static const EbmlElement * BlobBlockKey(const KaxBlockBlob & aBlob)
{
  // the conversion operators are non-const, but only the object identity is
  // read here, so lifting constness is safe
  auto & aMutableBlob = const_cast<KaxBlockBlob &>(aBlob);
  if (aBlob.IsSimpleBlock())
    return &static_cast<const KaxSimpleBlock &>(aMutableBlob);
  return &static_cast<const KaxBlockGroup &>(aMutableBlob);
}

void KaxCues::NotifyClusterRendered(const KaxCluster & aCluster)
{
  // any associated Cluster render freezes the configuration, in both modes
  LockTrackingConfig();

  if (!bCodecStateTracking)
    return;

  // snapshot the physical block order of this Cluster. A Cluster can be
  // rendered several times at different output positions, so replace any
  // previous snapshot of the same object.
  TrackingCluster snapshot;
  snapshot.Cluster = &aCluster;

  for (auto&& element : aCluster.GetElementList()) {
    if (EbmlId(*element) != EBML_ID(KaxBlockGroup) &&
        EbmlId(*element) != EBML_ID(KaxSimpleBlock))
      continue;

    TrackingBlock aBlock;
    aBlock.BlockKey = element;

    if (EbmlId(*element) == EBML_ID(KaxBlockGroup)) {
      aBlock.Group = static_cast<const KaxBlockGroup *>(element);
      aBlock.TrackNumber = aBlock.Group->TrackNumber();
      aBlock.HasOwnState =
        aBlock.Group->FindFirstElt(EBML_INFO(KaxCodecState)) != nullptr;
    } else {
      const auto & simple = *static_cast<const KaxSimpleBlock *>(element);
      aBlock.TrackNumber = simple.TrackNum();
    }

    snapshot.Blocks.push_back(aBlock);
  }

  auto it = std::find_if(myTrackingClusters.begin(), myTrackingClusters.end(),
    [&](const TrackingCluster & aEntry) { return aEntry.Cluster == &aCluster; });
  if (it != myTrackingClusters.end())
    *it = std::move(snapshot);
  else
    myTrackingClusters.push_back(std::move(snapshot));

  RebuildTrackingCues();
}

void KaxCues::RebuildTrackingCues()
{
  // the generated CuePoint elements are fully derived from the source
  // Clusters and the registered blobs: drop them all, then regenerate so
  // that a re-render never leaves stale addresses or duplicate entries
  for (size_t idx = ListSize(); idx-- > 0;) {
    EbmlElement * aElt = (*this)[idx];
    if (EbmlId(*aElt) == EBML_ID(KaxCuePoint)) {
      delete aElt;
      Remove(idx);
    }
  }

  // index the selected blocks by their physical object identity
  std::map<const EbmlElement *, const KaxBlockBlob *> selected;
  for (auto&& aBlob : myTempReferences)
    selected[BlobBlockKey(*aBlob)] = aBlob;

  // CodecState in effect per track: physical file order, not CueTime order
  std::map<uint32, const KaxBlockGroup *> currentAnchor;

  for (auto&& aEntry : myTrackingClusters) {
    uint64 aBlockNumber = 0;
    for (auto&& aBlock : aEntry.Blocks) {
      ++aBlockNumber; // 1 based physical index, laced groups count once

      if (aBlock.HasOwnState)
        currentAnchor[aBlock.TrackNumber] = aBlock.Group;

      auto selectedIt = selected.find(aBlock.BlockKey);
      if (selectedIt == selected.end())
        continue; // not an index point, but it still updated the state above

      const KaxBlockBlob & aBlob = *selectedIt->second;

      // base entry (timecode, track, cluster position, references and the
      // group's own CodecState when it carries one) follows the legacy path
      auto & NewPoint = AddNewChild<KaxCuePoint>(*this);
      NewPoint.PositionSet(aBlob, GlobalTimecodeScale());
      auto & NewPositions = GetChild<KaxCueTrackPositions>(NewPoint);

      auto & TheBlockNumber = GetChild<KaxCueBlockNumber>(NewPositions);
      *static_cast<EbmlUInteger *>(&TheBlockNumber) = aBlockNumber;

      // resolve the state active at this physical position, even when the
      // anchoring BlockGroup lives in an earlier Cluster
      uint64 aStatePosition = 0;
      auto anchorIt = currentAnchor.find(aBlock.TrackNumber);
      if (anchorIt != currentAnchor.end() && anchorIt->second != nullptr) {
        const KaxBlockGroup * anchorGroup = anchorIt->second;
        const auto * aState =
          static_cast<const KaxCodecState *>(anchorGroup->FindFirstElt(EBML_INFO(KaxCodecState)));
        if (aState != nullptr) {
          const KaxSegment * aSegment =
            anchorGroup->GetParentCluster()->GetParentSegment();
          aStatePosition = aSegment->GetRelativePosition(aState->GetElementPosition());
        }
      }

      auto * existingState =
        static_cast<KaxCueCodecState *>(NewPositions.FindFirstElt(EBML_INFO(KaxCueCodecState)));
      if (existingState == nullptr) {
        existingState = &AddNewChild<KaxCueCodecState>(NewPositions);
      }
      // value 0 is the format default and gets omitted on Render()
      *static_cast<EbmlUInteger *>(existingState) = aStatePosition;
    }
  }
}

/*!
  \warning Assume that the list has been sorted (Sort())
*/
const KaxCuePoint * KaxCues::GetTimecodePoint(uint64 aTimecode) const
{
  const uint64 TimecodeToLocate = aTimecode / GlobalTimecodeScale();
  const KaxCuePoint * aPointPrev = nullptr;
  uint64 aPrevTime = 0;
  uint64 aNextTime = EBML_PRETTYLONGINT(0xFFFFFFFFFFFF);

  EBML_MASTER_CONST_ITERATOR Itr;
  for (Itr = begin(); Itr != end(); ++Itr) {
    if (EbmlId(*(*Itr)) == EBML_ID(KaxCuePoint)) {
      auto tmp = static_cast<const KaxCuePoint *>(*Itr);
      // check the tile
      auto aTime = static_cast<const KaxCueTime *>(tmp->FindFirstElt(EBML_INFO(KaxCueTime)));
      if (aTime != nullptr) {
        auto _Time = static_cast<uint64>(*aTime);
        if (_Time > aPrevTime && _Time < TimecodeToLocate) {
          aPrevTime = _Time;
          aPointPrev = tmp;
        }
        if (_Time < aNextTime && _Time > TimecodeToLocate) {
          aNextTime= _Time;
        }
      }
    }
  }

  return aPointPrev;
}

uint64 KaxCues::GetTimecodePosition(uint64 aTimecode) const
{
  const KaxCuePoint * const aPoint = GetTimecodePoint(aTimecode);
  if (aPoint == nullptr)
    return 0;

  const KaxCueTrackPositions * const aTrack = aPoint->GetSeekPosition();
  if (aTrack == nullptr)
    return 0;

  return aTrack->ClusterPosition();
}

const KaxCueTrackPositions * KaxCues::GetDecodePosition(uint64 aTimecode, uint64 aTrack) const
{
  const uint64 TimecodeToLocate = aTimecode / GlobalTimecodeScale();
  const KaxCueTrackPositions * aResult = nullptr;
  uint64 aBestTime = 0;
  uint64 aBestClusterPos = 0;
  uint64 aBestBlockNumber = 0;
  bool   aBestSet = false;

  for (auto&& aPointElt : GetElementList()) {
    if (EbmlId(*aPointElt) != EBML_ID(KaxCuePoint))
      continue;

    const auto * aPoint = static_cast<const KaxCuePoint *>(aPointElt);
    const auto * aTime =
      static_cast<const KaxCueTime *>(aPoint->FindFirstElt(EBML_INFO(KaxCueTime)));
    if (aTime == nullptr)
      continue;

    const uint64 aCueTime = static_cast<uint64>(*aTime);
    if (aCueTime > TimecodeToLocate)
      continue;

    for (auto&& aPosElt : aPoint->GetElementList()) {
      if (EbmlId(*aPosElt) != EBML_ID(KaxCueTrackPositions))
        continue;

      const auto * aPositions = static_cast<const KaxCueTrackPositions *>(aPosElt);
      if (aPositions->TrackNumber() != aTrack)
        continue;

      const uint64 aClusterPos = aPositions->ClusterPosition();
      const uint64 aBlockNo = aPositions->BlockNumber();

      // latest timecode wins; on ties the earlier physical media position wins
      const bool closer =
        !aBestSet ||
        aCueTime > aBestTime ||
        (aCueTime == aBestTime &&
         (aClusterPos < aBestClusterPos ||
          (aClusterPos == aBestClusterPos && aBlockNo < aBestBlockNumber)));

      if (closer) {
        aBestSet = true;
        aBestTime = aCueTime;
        aBestClusterPos = aClusterPos;
        aBestBlockNumber = aBlockNo;
        aResult = aPositions;
      }
    }
  }

  return aResult;
}

} // namespace libmatroska
