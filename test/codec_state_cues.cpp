/****************************************************************************
** libmatroska : parse Matroska files, see http://www.matroska.org/
**
** Regression tests for KaxCues CodecState tracking.
**
** This file is compiled by task_support/run.sh together with the production
** sources; it only uses the C++ standard library and the bundled libebml.
**
**********************************************************************/

#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

#include "task_support/check.h"

#include "ebml/EbmlStream.h"
#include "ebml/EbmlVoid.h"
#include "ebml/MemIOCallback.h"
#include "matroska/KaxBlock.h"
#include "matroska/KaxCluster.h"
#include "matroska/KaxCues.h"
#include "matroska/KaxCuesData.h"
#include "matroska/KaxSegment.h"
#include "matroska/KaxSemantic.h"
#include "matroska/KaxTracks.h"

using namespace libebml;
using namespace libmatroska;

static constexpr uint64 SCALE = 1000000; // 1 ms

namespace {

struct CueInfo {
  uint64 Time;       // scaled tick
  uint16 Track;
  uint64 ClusterPos;
  uint64 BlockNumber;
  uint64 StatePos;
};

std::vector<CueInfo> CollectCues(const KaxCues & aCues)
{
  std::vector<CueInfo> aResult;
  for (auto&& aPointElt : aCues.GetElementList()) {
    if (EbmlId(*aPointElt) != EBML_ID(KaxCuePoint))
      continue;
    const auto & aPoint = *static_cast<const KaxCuePoint *>(aPointElt);
    const auto * aTime =
      static_cast<const KaxCueTime *>(aPoint.FindFirstElt(EBML_INFO(KaxCueTime)));
    for (auto&& aPosElt : aPoint.GetElementList()) {
      if (EbmlId(*aPosElt) != EBML_ID(KaxCueTrackPositions))
        continue;
      const auto & aPos = *static_cast<const KaxCueTrackPositions *>(aPosElt);
      aResult.push_back({
        aTime ? static_cast<uint64>(*aTime) : 0,
        aPos.TrackNumber(),
        aPos.ClusterPosition(),
        aPos.BlockNumber(),
        aPos.CodecStatePosition()
      });
    }
  }
  return aResult;
}

const CueInfo * FindCue(const std::vector<CueInfo> & aCues,
                        uint64 aTime, uint16 aTrack, uint64 aBlockNumber)
{
  for (auto&& aCue : aCues) {
    if (aCue.Time == aTime && aCue.Track == aTrack &&
        aCue.BlockNumber == aBlockNumber)
      return &aCue;
  }
  return nullptr;
}

void SetupTrack(KaxTrackEntry & aTrack, uint16 aNumber)
{
  aTrack.SetGlobalTimecodeScale(SCALE);
  GetChild<KaxTrackNumber>(aTrack).SetValue(aNumber);
  aTrack.EnableLacing(true);
}

KaxBlockGroup & AddOldBlock(KaxCluster & aCluster, KaxTrackEntry & aTrack,
                            uint64 aTime, const binary * aData, size_t aSize)
{
  KaxBlockGroup * aGroup = nullptr;
  auto * aBuffer = new DataBuffer(const_cast<binary *>(aData),
                                  static_cast<uint32>(aSize));
  aCluster.AddFrame(aTrack, aTime, *aBuffer, aGroup, LACING_NONE);
  return *aGroup;
}

KaxBlockBlob & AddSimpleBlob(KaxCluster & aCluster, KaxTrackEntry & aTrack,
                             uint64 aTime, const binary * aData, size_t aSize,
                             LacingType aLacing = LACING_NONE)
{
  auto * aBlob = new KaxBlockBlob(BLOCK_BLOB_ALWAYS_SIMPLE);
  aBlob->SetParent(aCluster);
  aCluster.AddBlockBlob(aBlob);
  auto * aBuffer = new DataBuffer(const_cast<binary *>(aData),
                                  static_cast<uint32>(aSize));
  aBlob->AddFrameAuto(aTrack, aTime, *aBuffer, aLacing);
  return *aBlob;
}

KaxBlockBlob & AddGroupBlob(KaxCluster & aCluster, KaxTrackEntry & aTrack,
                            uint64 aTime, const binary * aData, size_t aSize)
{
  auto * aBlob = new KaxBlockBlob(BLOCK_BLOB_NO_SIMPLE);
  aBlob->SetParent(aCluster);
  aCluster.AddBlockBlob(aBlob);
  auto * aBuffer = new DataBuffer(const_cast<binary *>(aData),
                                  static_cast<uint32>(aSize));
  aBlob->AddFrameAuto(aTrack, aTime, *aBuffer, LACING_NONE);
  return *aBlob;
}

// Blob-owned blocks must be detached from their Cluster before the blobs
// die, otherwise both containers would delete the same objects.
struct BlockDetacher {
  std::vector<KaxCluster *> Clusters;
  ~BlockDetacher() {
    for (auto * aCluster : Clusters) {
      for (size_t i = aCluster->ListSize(); i-- > 0;) {
        auto * aElt = (*aCluster)[i];
        if (EbmlId(*aElt) == EBML_ID(KaxBlockGroup) ||
            EbmlId(*aElt) == EBML_ID(KaxSimpleBlock))
          aCluster->Remove(i);
      }
    }
  }
};

bool StateBytesAt(const MemIOCallback & aOutput, uint64 aSegmentDataStart,
                  uint64 aRelativePos, const binary * aPayload, size_t aSize)
{
  const uint64 aAbsPos = aSegmentDataStart + aRelativePos;
  const binary * aBase = aOutput.GetDataBuffer();
  if (aBase[aAbsPos] != 0xA4) // EBML ID of KaxCodecState
    return false;
  if (aBase[aAbsPos + 1] != static_cast<binary>(0x80 + aSize))
    return false;
  return std::memcmp(aBase + aAbsPos + 2, aPayload, aSize) == 0;
}

uint64 SegmentDataStart(const KaxSegment & aSegment)
{
  return aSegment.GetElementPosition() + aSegment.HeadSize();
}

// An IOCallback that fails once more than FailAfter bytes have been written.
class FailingIOCallback : public IOCallback {
  public:
    explicit FailingIOCallback(uint64 aFailAfter) : mFailAfter(aFailAfter) {}

    uint32 read(void * aBuffer, size_t aSize) override {
      return mInner.read(aBuffer, aSize);
    }
    void setFilePointer(int64 aOffset, seek_mode aMode = seek_beginning) override {
      mInner.setFilePointer(aOffset, aMode);
    }
    size_t write(const void * aBuffer, size_t aSize) override {
      if (mWritten + aSize > mFailAfter)
        throw std::runtime_error("simulated write failure");
      const size_t aWritten = mInner.write(aBuffer, aSize);
      mWritten += aWritten;
      return aWritten;
    }
    uint64 getFilePointer() override { return mInner.getFilePointer(); }
    void close() override {}

  private:
    MemIOCallback mInner;
    uint64 mWritten{0};
    uint64 mFailAfter;
};

const binary PAYLOAD_A[] = {0xA1, 0xB2, 0xC3, 0xD4};
const binary PAYLOAD_B[] = {0x01, 0x02, 0x03, 0x04, 0x05};
const binary PAYLOAD_C[] = {0x5A, 0xA5, 0xCC};
const binary PAYLOAD_D[] = {0xDD, 0xEE};
const binary PAYLOAD_E[] = {0x7E, 0x57, 0x31};
const binary FRAME[]     = {0x10, 0x20, 0x30, 0x40};
const binary FRAME2[]    = {0x11, 0x21, 0x31, 0x41, 0x51};

} // namespace

static std::unique_ptr<KaxCues> ParseCues(const MemIOCallback & aEncoded);

// ---------------------------------------------------------------------------
// inheritance
// ---------------------------------------------------------------------------

static int inheritance_basic()
{
  MemIOCallback aOutput;
  KaxSegment aSegment;
  aSegment.WriteHead(aOutput, 5, false);

  KaxTrackEntry aTrack1, aTrack2;
  SetupTrack(aTrack1, 1);
  SetupTrack(aTrack2, 2);

  std::vector<std::unique_ptr<KaxBlockBlob>> aBlobs;
  aBlobs.reserve(16);
  auto wrapOld = [&](KaxBlockGroup & aGroup) -> KaxBlockBlob & {
    auto * aBlob = new KaxBlockBlob(BLOCK_BLOB_NO_SIMPLE);
    aBlob->SetBlockGroup(aGroup);
    aBlobs.emplace_back(aBlob);
    return *aBlob;
  };

  KaxCues aCues;
  aCues.SetGlobalTimecodeScale(SCALE);
  TASK_CHECK(aCues.SetCodecStateTracking(true));

  // Cluster 1: old-school direct BlockGroups.
  // G1 carries CodecState A but is NOT indexed; G2/G2b share the same tick
  // on the same track; G3 belongs to track 2 and never sees any state.
  KaxCluster aC1;
  aC1.SetParent(aSegment);
  aC1.InitTimecode(0, SCALE);

  KaxBlockGroup & g1 = AddOldBlock(aC1, aTrack1, 0, FRAME, sizeof(FRAME));
  GetChild<KaxCodecState>(g1).CopyBuffer(PAYLOAD_A, sizeof(PAYLOAD_A));
  wrapOld(g1); // kept alive, not registered

  KaxBlockGroup & g2  = AddOldBlock(aC1, aTrack1, 10 * SCALE, FRAME, sizeof(FRAME));
  KaxBlockGroup & g2b = AddOldBlock(aC1, aTrack1, 10 * SCALE, FRAME2, sizeof(FRAME2));
  KaxBlockGroup & g3  = AddOldBlock(aC1, aTrack2, 10 * SCALE, FRAME, sizeof(FRAME));
  auto & refG2  = wrapOld(g2);
  auto & refG2b = wrapOld(g2b);
  auto & refG3  = wrapOld(g3);
  TASK_CHECK(aCues.AddBlockBlob(refG2));
  TASK_CHECK(aCues.AddBlockBlob(refG2b));
  TASK_CHECK(aCues.AddBlockBlob(refG3));
  // registering the same block twice must still produce a single entry
  TASK_CHECK(aCues.AddBlockBlob(refG2));

  aC1.Render(aOutput, aCues, false);

  const uint64 anchorA =
    aSegment.GetRelativePosition(GetChild<KaxCodecState>(g1).GetElementPosition());
  TASK_CHECK(anchorA > 0);
  TASK_CHECK(StateBytesAt(aOutput, SegmentDataStart(aSegment), anchorA,
                          PAYLOAD_A, sizeof(PAYLOAD_A)));

  // Cluster 2: blob path, mixing SimpleBlocks and a block group blob.
  KaxCluster aC2;
  aC2.SetParent(aSegment);
  aC2.SetPreviousTimecode(20 * SCALE, SCALE);

  auto & b1 = AddSimpleBlob(aC2, aTrack1, 20 * SCALE, FRAME, sizeof(FRAME));
  // B2 switches track 1 to CodecState B and is itself not indexed
  auto & b2 = AddGroupBlob(aC2, aTrack1, 30 * SCALE, FRAME, sizeof(FRAME));
  KaxBlockGroup & b2Group = b2;
  GetChild<KaxCodecState>(b2Group).CopyBuffer(PAYLOAD_B, sizeof(PAYLOAD_B));
  // laced SimpleBlock: two frames, still one physical block
  auto & b3 = AddSimpleBlob(aC2, aTrack1, 40 * SCALE, FRAME, sizeof(FRAME), LACING_XIPH);
  auto * aLaceBuffer = new DataBuffer(const_cast<binary *>(FRAME2), sizeof(FRAME2));
  b3.AddFrameAuto(aTrack1, 40 * SCALE, *aLaceBuffer, LACING_XIPH);
  auto & b4 = AddSimpleBlob(aC2, aTrack2, 40 * SCALE, FRAME, sizeof(FRAME));
  aBlobs.emplace_back(&b1);
  aBlobs.emplace_back(&b2);
  aBlobs.emplace_back(&b3);
  aBlobs.emplace_back(&b4);
  TASK_CHECK(aCues.AddBlockBlob(b1));
  TASK_CHECK(aCues.AddBlockBlob(b3));
  TASK_CHECK(aCues.AddBlockBlob(b4));

  aC2.Render(aOutput, aCues, false);

  const uint64 anchorB =
    aSegment.GetRelativePosition(GetChild<KaxCodecState>(b2Group).GetElementPosition());
  TASK_CHECK(anchorB > 0 && anchorB != anchorA);
  TASK_CHECK(StateBytesAt(aOutput, SegmentDataStart(aSegment), anchorB,
                          PAYLOAD_B, sizeof(PAYLOAD_B)));

  // Cluster 3: state B must still be in effect for track 1, track 2 stays 0.
  KaxCluster aC3;
  aC3.SetParent(aSegment);
  aC3.SetPreviousTimecode(50 * SCALE, SCALE);
  KaxBlockGroup & g4 = AddOldBlock(aC3, aTrack1, 50 * SCALE, FRAME, sizeof(FRAME));
  KaxBlockGroup & g5 = AddOldBlock(aC3, aTrack2, 50 * SCALE, FRAME, sizeof(FRAME));
  auto & refG4 = wrapOld(g4);
  auto & refG5 = wrapOld(g5);
  TASK_CHECK(aCues.AddBlockBlob(refG4));
  TASK_CHECK(aCues.AddBlockBlob(refG5));
  aC3.Render(aOutput, aCues, false);

  BlockDetacher aDetacher{{&aC1, &aC2, &aC3}};

  const auto aCueList = CollectCues(aCues);
  // G2, G2b, G3, B1, B3, B4, G4, G5: eight distinct index points
  TASK_CHECK(aCueList.size() == 8);

  const CueInfo * cG2  = FindCue(aCueList, 10, 1, 2);
  const CueInfo * cG2b = FindCue(aCueList, 10, 1, 3);
  const CueInfo * cG3  = FindCue(aCueList, 10, 2, 4);
  const CueInfo * cB1  = FindCue(aCueList, 20, 1, 1);
  const CueInfo * cB3  = FindCue(aCueList, 40, 1, 3);
  const CueInfo * cB4  = FindCue(aCueList, 40, 2, 4);
  const CueInfo * cG4  = FindCue(aCueList, 50, 1, 1);
  const CueInfo * cG5  = FindCue(aCueList, 50, 2, 2);
  TASK_CHECK(cG2 && cG2b && cG3 && cB1 && cB3 && cB4 && cG4 && cG5);

  // state inheritance in physical file order, across cluster boundaries
  TASK_CHECK(cG2->StatePos == anchorA);
  TASK_CHECK(cG2b->StatePos == anchorA);
  TASK_CHECK(cB1->StatePos == anchorA);
  TASK_CHECK(cB3->StatePos == anchorB);
  TASK_CHECK(cG4->StatePos == anchorB);
  // tracks never seeing a state report 0 and cannot inherit another track's
  TASK_CHECK(cG3->StatePos == 0);
  TASK_CHECK(cB4->StatePos == 0);
  TASK_CHECK(cG5->StatePos == 0);

  // block numbers are relative to each cluster
  TASK_CHECK(cG2->ClusterPos == aSegment.GetRelativePosition(aC1));
  TASK_CHECK(cB1->ClusterPos == aSegment.GetRelativePosition(aC2));
  TASK_CHECK(cG4->ClusterPos == aSegment.GetRelativePosition(aC3));

  return 0;
}

static int inheritance_default_mode()
{
  MemIOCallback aOutput;
  KaxSegment aSegment;
  aSegment.WriteHead(aOutput, 5, false);

  KaxTrackEntry aTrack;
  SetupTrack(aTrack, 1);

  // configuration is free before any registration/render
  KaxCues aCues;
  aCues.SetGlobalTimecodeScale(SCALE);
  TASK_CHECK(aCues.SetCodecStateTracking(true));
  TASK_CHECK(aCues.SetCodecStateTracking(false));
  TASK_CHECK(!aCues.CodecStateTracking());

  KaxCluster aCluster;
  aCluster.SetParent(aSegment);
  aCluster.InitTimecode(0, SCALE);

  KaxBlockGroup & g1 = AddOldBlock(aCluster, aTrack, 0, FRAME, sizeof(FRAME));
  GetChild<KaxCodecState>(g1).CopyBuffer(PAYLOAD_A, sizeof(PAYLOAD_A));
  KaxBlockGroup & g2 = AddOldBlock(aCluster, aTrack, 10 * SCALE, FRAME2, sizeof(FRAME2));

  std::vector<std::unique_ptr<KaxBlockBlob>> aBlobs;
  aBlobs.reserve(16);
  auto makeRef = [&](KaxBlockGroup & aGroup) -> KaxBlockBlob & {
    auto * aBlob = new KaxBlockBlob(BLOCK_BLOB_NO_SIMPLE);
    aBlob->SetBlockGroup(aGroup);
    aBlobs.emplace_back(aBlob);
    return *aBlob;
  };
  auto & ref1 = makeRef(g1);
  auto & ref2 = makeRef(g2);
  TASK_CHECK(aCues.AddBlockBlob(ref1));
  TASK_CHECK(aCues.AddBlockBlob(ref2));

  // too late: the mode is frozen once a block has been registered
  TASK_CHECK(!aCues.SetCodecStateTracking(true));
  TASK_CHECK(!aCues.CodecStateTracking());

  aCluster.Render(aOutput, aCues, false);

  const uint64 anchorA =
    aSegment.GetRelativePosition(GetChild<KaxCodecState>(g1).GetElementPosition());

  // verify the actual wire output: render then reparse like a real reader
  MemIOCallback aEncoded;
  aCues.Render(aEncoded, false);
  BlockDetacher aDetacher{{&aCluster}};
  auto aParsed = ParseCues(aEncoded);
  TASK_CHECK(static_cast<bool>(aParsed));

  const auto aCueList = CollectCues(*aParsed);
  TASK_CHECK(aCueList.size() == 2);

  // legacy output has no CueBlockNumber anywhere
  unsigned int aBlockNumberCount = 0;
  unsigned int aCodecStateCount = 0;
  for (auto&& aPointElt : aParsed->GetElementList()) {
    for (auto&& aPosElt : static_cast<EbmlMaster &>(*aPointElt).GetElementList()) {
      if (EbmlId(*aPosElt) == EBML_ID(KaxCueTrackPositions)) {
        for (auto&& aChild : static_cast<EbmlMaster &>(*aPosElt).GetElementList()) {
          if (EbmlId(*aChild) == EBML_ID(KaxCueBlockNumber))
            ++aBlockNumberCount;
          if (EbmlId(*aChild) == EBML_ID(KaxCueCodecState))
            ++aCodecStateCount;
        }
      }
    }
  }
  TASK_CHECK(aBlockNumberCount == 0);
  // only the group carrying its own state gets a CueCodecState in legacy mode
  TASK_CHECK(aCodecStateCount == 1);
  const CueInfo * cWithState = nullptr;
  const CueInfo * cWithoutState = nullptr;
  for (auto&& aCue : aCueList) {
    if (aCue.StatePos != 0)
      cWithState = &aCue;
    else
      cWithoutState = &aCue;
  }
  TASK_CHECK(cWithState != nullptr && cWithoutState != nullptr);
  TASK_CHECK(cWithState->StatePos == anchorA);
  TASK_CHECK(cWithoutState->StatePos == 0);

  // an associated Cluster render also freezes the mode, even with no block
  // registered at all
  {
    MemIOCallback aSecondOutput;
    KaxSegment aSecondSegment;
    aSecondSegment.WriteHead(aSecondOutput, 5, false);
    KaxCues aLateCues;
    aLateCues.SetGlobalTimecodeScale(SCALE);
    TASK_CHECK(!aLateCues.CodecStateTracking());
    KaxCluster aLateCluster;
    aLateCluster.SetParent(aSecondSegment);
    aLateCluster.InitTimecode(0, SCALE);
    aLateCluster.Render(aSecondOutput, aLateCues, false);
    TASK_CHECK(!aLateCues.SetCodecStateTracking(true));
    TASK_CHECK(!aLateCues.CodecStateTracking());
    // re-setting the same (disabled) value stays accepted and harmless
    TASK_CHECK(aLateCues.SetCodecStateTracking(false));
  }

  return 0;
}

// ---------------------------------------------------------------------------
// relocation
// ---------------------------------------------------------------------------

static int relocation_rerender()
{
  KaxTrackEntry aTrack1, aTrack2;
  SetupTrack(aTrack1, 1);
  SetupTrack(aTrack2, 2);

  KaxCues aCues;
  aCues.SetGlobalTimecodeScale(SCALE);
  TASK_CHECK(aCues.SetCodecStateTracking(true));

  // the state anchor lives in an earlier cluster than the indexed blocks
  KaxCluster aAnchorCluster;
  aAnchorCluster.InitTimecode(0, SCALE);
  KaxBlockGroup & gState = AddOldBlock(aAnchorCluster, aTrack1, 0, FRAME, sizeof(FRAME));
  GetChild<KaxCodecState>(gState).CopyBuffer(PAYLOAD_C, sizeof(PAYLOAD_C));

  KaxCluster aCueCluster;
  aCueCluster.SetPreviousTimecode(10 * SCALE, SCALE);
  auto & bSimple = AddSimpleBlob(aCueCluster, aTrack1, 10 * SCALE, FRAME, sizeof(FRAME));
  auto & bTrack2 = AddSimpleBlob(aCueCluster, aTrack2, 10 * SCALE, FRAME2, sizeof(FRAME2));

  std::vector<std::unique_ptr<KaxBlockBlob>> aBlobs;
  aBlobs.reserve(16);
  auto * stateRef = new KaxBlockBlob(BLOCK_BLOB_NO_SIMPLE);
  stateRef->SetBlockGroup(gState); // alive, deliberately not registered
  aBlobs.emplace_back(stateRef);
  aBlobs.emplace_back(&bSimple);
  aBlobs.emplace_back(&bTrack2);
  TASK_CHECK(aCues.AddBlockBlob(bSimple));
  TASK_CHECK(aCues.AddBlockBlob(bTrack2));

  // ---- first render: compact output without any prefix ----
  MemIOCallback aOutput1;
  KaxSegment aSegment;
  aSegment.WriteHead(aOutput1, 5, false);
  aAnchorCluster.SetParent(aSegment);
  aCueCluster.SetParent(aSegment);
  aAnchorCluster.Render(aOutput1, aCues, false);
  aCueCluster.Render(aOutput1, aCues, false);

  const uint64 anchor1 =
    aSegment.GetRelativePosition(GetChild<KaxCodecState>(gState).GetElementPosition());
  auto aFirstCues = CollectCues(aCues);
  TASK_CHECK(aFirstCues.size() == 2);
  for (auto&& aCue : aFirstCues)
    TASK_CHECK(aCue.StatePos == (aCue.Track == 1 ? anchor1 : 0));

  // ---- second render: same source objects, new output prefixed by Void ----
  MemIOCallback aOutput2;
  aSegment.WriteHead(aOutput2, 5, false);
  EbmlVoid aPrefix;
  aPrefix.SetSize(42);
  aPrefix.Render(aOutput2, false);

  // re-rendering the same clusters must be allowed and must not consume the
  // registrations or leave stale addresses / duplicate cues
  aAnchorCluster.Render(aOutput2, aCues, false);
  aCueCluster.Render(aOutput2, aCues, false);

  MemIOCallback aEncoded;
  aCues.Render(aEncoded, false);

  BlockDetacher aDetacher{{&aAnchorCluster, &aCueCluster}};

  const uint64 anchor2 =
    aSegment.GetRelativePosition(GetChild<KaxCodecState>(gState).GetElementPosition());
  TASK_CHECK(anchor2 != anchor1);
  TASK_CHECK(StateBytesAt(aOutput2, SegmentDataStart(aSegment), anchor2,
                          PAYLOAD_C, sizeof(PAYLOAD_C)));

  auto aSecondCues = CollectCues(aCues);
  TASK_CHECK(aSecondCues.size() == 2); // no duplicates
  const uint64 aRelocatedClusterPos = aSegment.GetRelativePosition(aCueCluster);
  for (auto&& aCue : aSecondCues) {
    if (aCue.Track == 1) {
      TASK_CHECK(aCue.StatePos == anchor2);
      TASK_CHECK(aCue.ClusterPos == aRelocatedClusterPos);
      TASK_CHECK(aCue.BlockNumber == 1);
    } else {
      TASK_CHECK(aCue.StatePos == 0);
      TASK_CHECK(aCue.ClusterPos == aRelocatedClusterPos);
      TASK_CHECK(aCue.BlockNumber == 2);
    }
    // nothing points back at the first render's addresses
    TASK_CHECK(aCue.StatePos != anchor1 || aCue.Track != 1);
  }

  // the serialized cues themselves carry only the relocated addresses
  TASK_CHECK(aEncoded.GetDataBufferSize() > 0);

  return 0;
}

static int relocation_write_failure_retry()
{
  KaxTrackEntry aTrack;
  SetupTrack(aTrack, 1);

  KaxCues aCues;
  aCues.SetGlobalTimecodeScale(SCALE);
  TASK_CHECK(aCues.SetCodecStateTracking(true));

  // cluster rendered successfully before the failure: its cue must survive
  KaxCluster aGoodCluster;
  aGoodCluster.InitTimecode(0, SCALE);
  KaxBlockGroup & gGood = AddOldBlock(aGoodCluster, aTrack, 0, FRAME, sizeof(FRAME));
  GetChild<KaxCodecState>(gGood).CopyBuffer(PAYLOAD_D, sizeof(PAYLOAD_D));

  // blob-path cluster that will fail mid-write
  KaxCluster aFailingCluster;
  aFailingCluster.SetPreviousTimecode(10 * SCALE, SCALE);
  auto & bLater = AddGroupBlob(aFailingCluster, aTrack, 10 * SCALE, FRAME, sizeof(FRAME));
  GetChild<KaxCodecState>(static_cast<KaxBlockGroup &>(bLater))
    .CopyBuffer(PAYLOAD_E, sizeof(PAYLOAD_E));
  auto & bSimple = AddSimpleBlob(aFailingCluster, aTrack, 20 * SCALE, FRAME2, sizeof(FRAME2));

  std::vector<std::unique_ptr<KaxBlockBlob>> aBlobs;
  aBlobs.reserve(16);
  auto * goodRef = new KaxBlockBlob(BLOCK_BLOB_NO_SIMPLE);
  goodRef->SetBlockGroup(gGood);
  aBlobs.emplace_back(goodRef);
  aBlobs.emplace_back(&bLater);
  aBlobs.emplace_back(&bSimple);
  TASK_CHECK(aCues.AddBlockBlob(*goodRef));
  TASK_CHECK(aCues.AddBlockBlob(bLater));
  TASK_CHECK(aCues.AddBlockBlob(bSimple));

  MemIOCallback aOutput1;
  KaxSegment aSegment;
  aSegment.WriteHead(aOutput1, 5, false);
  aGoodCluster.SetParent(aSegment);
  aFailingCluster.SetParent(aSegment);
  aGoodCluster.Render(aOutput1, aCues, false);
  TASK_CHECK(CollectCues(aCues).size() == 1);

  const size_t aEltBeforeFailure = aFailingCluster.ListSize();
  bool aThrew = false;
  try {
    FailingIOCallback aFailing(4); // dies inside the cluster head
    aFailingCluster.Render(aFailing, aCues, false);
  } catch (const std::exception &) {
    aThrew = true;
  }
  TASK_CHECK(aThrew);

  // the failed render committed nothing: old result kept, no partial entry
  TASK_CHECK(CollectCues(aCues).size() == 1);
  // the pushed blob-owned blocks were detached, leaving only the mandatory
  // Cluster children, so a retry cannot push the same elements twice
  TASK_CHECK(aFailingCluster.ListSize() == aEltBeforeFailure);
  bool aBlockLeftover = false;
  for (auto&& aElt : aFailingCluster.GetElementList()) {
    if (EbmlId(*aElt) == EBML_ID(KaxBlockGroup) ||
        EbmlId(*aElt) == EBML_ID(KaxSimpleBlock))
      aBlockLeftover = true;
  }
  TASK_CHECK(!aBlockLeftover);

  // repair the output and retry everything on a fresh callback
  MemIOCallback aOutput2;
  aSegment.WriteHead(aOutput2, 5, false);
  aGoodCluster.Render(aOutput2, aCues, false);
  aFailingCluster.Render(aOutput2, aCues, false);

  BlockDetacher aDetacher{{&aGoodCluster, &aFailingCluster}};

  const auto aCueList = CollectCues(aCues);
  TASK_CHECK(aCueList.size() == 3); // still exactly one entry per registered block
  const CueInfo * cLater = FindCue(aCueList, 10, 1, 1);
  const CueInfo * cSimple = FindCue(aCueList, 20, 1, 2);
  TASK_CHECK(cLater && cSimple);

  const uint64 anchorE = aSegment.GetRelativePosition(
    GetChild<KaxCodecState>(static_cast<KaxBlockGroup &>(bLater)).GetElementPosition());
  TASK_CHECK(cLater->StatePos == anchorE);
  TASK_CHECK(cSimple->StatePos == anchorE); // inherited from the earlier state group
  TASK_CHECK(StateBytesAt(aOutput2, SegmentDataStart(aSegment), anchorE,
                          PAYLOAD_E, sizeof(PAYLOAD_E)));

  return 0;
}

// ---------------------------------------------------------------------------
// readback
// ---------------------------------------------------------------------------

static std::unique_ptr<KaxCues> ParseCues(const MemIOCallback & aEncoded)
{
  auto & aMutable = const_cast<MemIOCallback &>(aEncoded);
  aMutable.setFilePointer(0);
  EbmlStream aStream(aMutable);
  auto * aElement = aStream.FindNextID(EBML_INFO(KaxCues),
                                       aMutable.GetDataBufferSize());
  if (aElement == nullptr)
    return nullptr;
  auto * aParsed = dynamic_cast<KaxCues *>(aElement);
  if (aParsed == nullptr) {
    delete aElement;
    return nullptr;
  }
  int anUpper = 0;
  EbmlElement * aFound = nullptr;
  aParsed->Read(aStream, KaxCues::ClassInfos.Context, anUpper, aFound, true);
  aParsed->SetGlobalTimecodeScale(SCALE);
  return std::unique_ptr<KaxCues>(aParsed);
}

static int readback_decode_position()
{
  MemIOCallback aOutput;
  KaxSegment aSegment;
  aSegment.WriteHead(aOutput, 5, false);

  KaxTrackEntry aTrack1, aTrack2;
  SetupTrack(aTrack1, 1);
  SetupTrack(aTrack2, 2);

  std::vector<std::unique_ptr<KaxBlockBlob>> aBlobs;
  aBlobs.reserve(16);
  auto wrapOld = [&](KaxBlockGroup & aGroup) -> KaxBlockBlob & {
    auto * aBlob = new KaxBlockBlob(BLOCK_BLOB_NO_SIMPLE);
    aBlob->SetBlockGroup(aGroup);
    aBlobs.emplace_back(aBlob);
    return *aBlob;
  };

  KaxCues aCues;
  aCues.SetGlobalTimecodeScale(SCALE);
  TASK_CHECK(aCues.SetCodecStateTracking(true));

  KaxCluster aC1;
  aC1.SetParent(aSegment);
  aC1.InitTimecode(0, SCALE);
  KaxBlockGroup & g1 = AddOldBlock(aC1, aTrack1, 0, FRAME, sizeof(FRAME));
  GetChild<KaxCodecState>(g1).CopyBuffer(PAYLOAD_A, sizeof(PAYLOAD_A));
  wrapOld(g1);
  KaxBlockGroup & g2  = AddOldBlock(aC1, aTrack1, 10 * SCALE, FRAME, sizeof(FRAME));
  KaxBlockGroup & g2b = AddOldBlock(aC1, aTrack1, 10 * SCALE, FRAME2, sizeof(FRAME2));
  KaxBlockGroup & g3  = AddOldBlock(aC1, aTrack2, 10 * SCALE, FRAME, sizeof(FRAME));
  auto & refG2 = wrapOld(g2);
  auto & refG2b = wrapOld(g2b);
  auto & refG3 = wrapOld(g3);
  aCues.AddBlockBlob(refG2);
  aCues.AddBlockBlob(refG2b);
  aCues.AddBlockBlob(refG3);
  aC1.Render(aOutput, aCues, false);

  KaxCluster aC2;
  aC2.SetParent(aSegment);
  aC2.SetPreviousTimecode(20 * SCALE, SCALE);
  auto & b1 = AddSimpleBlob(aC2, aTrack1, 20 * SCALE, FRAME, sizeof(FRAME));
  auto & b3 = AddSimpleBlob(aC2, aTrack1, 40 * SCALE, FRAME, sizeof(FRAME));
  auto & b4 = AddSimpleBlob(aC2, aTrack2, 40 * SCALE, FRAME, sizeof(FRAME));
  aBlobs.emplace_back(&b1);
  aBlobs.emplace_back(&b3);
  aBlobs.emplace_back(&b4);
  aCues.AddBlockBlob(b1);
  aCues.AddBlockBlob(b3);
  aCues.AddBlockBlob(b4);
  aC2.Render(aOutput, aCues, false);

  const uint64 anchorA =
    aSegment.GetRelativePosition(GetChild<KaxCodecState>(g1).GetElementPosition());

  MemIOCallback aEncoded;
  aCues.Render(aEncoded, false);
  BlockDetacher aDetacher{{&aC1, &aC2}};

  // full reparse: the queries rely solely on the read-in Cue elements
  auto aParsed = ParseCues(aEncoded);
  TASK_CHECK(static_cast<bool>(aParsed));

  // deliberately shuffled query order, repeated calls
  const KaxCueTrackPositions * p45 =
    aParsed->GetDecodePosition(45 * SCALE, 1);
  const KaxCueTrackPositions * pNone =
    aParsed->GetDecodePosition(5 * SCALE, 1);
  const KaxCueTrackPositions * p10 =
    aParsed->GetDecodePosition(10 * SCALE, 1);
  const KaxCueTrackPositions * p25 =
    aParsed->GetDecodePosition(25 * SCALE, 1);
  const KaxCueTrackPositions * p10Again =
    aParsed->GetDecodePosition(10 * SCALE, 1);
  const KaxCueTrackPositions * pTrack2None =
    aParsed->GetDecodePosition(5 * SCALE, 2);
  const KaxCueTrackPositions * pTrack2_10 =
    aParsed->GetDecodePosition(10 * SCALE, 2);
  const KaxCueTrackPositions * pTrack2_40 =
    aParsed->GetDecodePosition(40 * SCALE, 2);
  const KaxCueTrackPositions * pTrack2_999 =
    aParsed->GetDecodePosition(999 * SCALE, 2);

  TASK_CHECK(pNone == nullptr);
  TASK_CHECK(pTrack2None == nullptr);
  TASK_CHECK(p10 != nullptr && p10 == p10Again);
  TASK_CHECK(p45 != nullptr && p25 != nullptr && pTrack2_10 != nullptr &&
             pTrack2_40 != nullptr && pTrack2_999 != nullptr);

  // equal timecodes resolve to the earlier physical block (block number 2)
  TASK_CHECK(p10->BlockNumber() == 2);
  TASK_CHECK(p10->ClusterPosition() == aSegment.GetRelativePosition(aC1));
  TASK_CHECK(p25->BlockNumber() == 1);                 // B1 in cluster 2
  TASK_CHECK(p45->BlockNumber() == 2);                 // B3 (second block of C2)
  TASK_CHECK(p45->CodecStatePosition() == anchorA);    // state carried on the wire
  TASK_CHECK(p10->CodecStatePosition() == anchorA);

  // the other track is fully independent and defaults to state 0
  TASK_CHECK(pTrack2_10->BlockNumber() == 4);
  TASK_CHECK(pTrack2_10->CodecStatePosition() == 0);
  TASK_CHECK(pTrack2_40->CodecStatePosition() == 0);
  TASK_CHECK(pTrack2_999->TrackNumber() == 2);

  // querying does not mutate the result set
  TASK_CHECK(aParsed->GetDecodePosition(10 * SCALE, 1) == p10);

  return 0;
}

static int readback_wire_defaults()
{
  MemIOCallback aOutput;
  KaxSegment aSegment;
  aSegment.WriteHead(aOutput, 5, false);

  KaxTrackEntry aTrack1, aTrack2;
  SetupTrack(aTrack1, 1);
  SetupTrack(aTrack2, 2);

  std::vector<std::unique_ptr<KaxBlockBlob>> aBlobs;
  aBlobs.reserve(16);
  auto wrapOld = [&](KaxBlockGroup & aGroup) -> KaxBlockBlob & {
    auto * aBlob = new KaxBlockBlob(BLOCK_BLOB_NO_SIMPLE);
    aBlob->SetBlockGroup(aGroup);
    aBlobs.emplace_back(aBlob);
    return *aBlob;
  };

  KaxCues aCues;
  aCues.SetGlobalTimecodeScale(SCALE);
  TASK_CHECK(aCues.SetCodecStateTracking(true));

  KaxCluster aCluster;
  aCluster.SetParent(aSegment);
  aCluster.InitTimecode(0, SCALE);
  KaxBlockGroup & g1 = AddOldBlock(aCluster, aTrack1, 0, FRAME, sizeof(FRAME));
  GetChild<KaxCodecState>(g1).CopyBuffer(PAYLOAD_A, sizeof(PAYLOAD_A));
  wrapOld(g1);
  KaxBlockGroup & g2 = AddOldBlock(aCluster, aTrack1, 10 * SCALE, FRAME, sizeof(FRAME));
  KaxBlockGroup & g3 = AddOldBlock(aCluster, aTrack2, 10 * SCALE, FRAME, sizeof(FRAME));
  auto & refG2 = wrapOld(g2);
  auto & refG3 = wrapOld(g3);
  aCues.AddBlockBlob(refG2);
  aCues.AddBlockBlob(refG3);
  aCluster.Render(aOutput, aCues, false);

  MemIOCallback aEncoded;
  aCues.Render(aEncoded, false);
  BlockDetacher aDetacher{{&aCluster}};

  auto aParsed = ParseCues(aEncoded);
  TASK_CHECK(static_cast<bool>(aParsed));
  const auto aCueList = CollectCues(*aParsed);
  TASK_CHECK(aCueList.size() == 2);

  // exactly one non-default state is on the wire; state 0 elements are
  // omitted but read back as 0
  unsigned int aWireStateCount = 0;
  unsigned int aWireBlockNumberCount = 0;
  for (auto&& aPointElt : aParsed->GetElementList()) {
    for (auto&& aPosElt : static_cast<EbmlMaster &>(*aPointElt).GetElementList()) {
      if (EbmlId(*aPosElt) != EBML_ID(KaxCueTrackPositions))
        continue;
      auto & aPos = static_cast<EbmlMaster &>(*aPosElt);
      if (aPos.FindFirstElt(EBML_INFO(KaxCueCodecState)) != nullptr)
        ++aWireStateCount;
      if (aPos.FindFirstElt(EBML_INFO(KaxCueBlockNumber)) != nullptr)
        ++aWireBlockNumberCount;
    }
  }
  TASK_CHECK(aWireStateCount == 1);
  TASK_CHECK(aWireBlockNumberCount == 2);

  const CueInfo * cTrack1 = nullptr;
  const CueInfo * cTrack2 = nullptr;
  for (auto&& aCue : aCueList) {
    if (aCue.Track == 1)
      cTrack1 = &aCue;
    if (aCue.Track == 2)
      cTrack2 = &aCue;
  }
  TASK_CHECK(cTrack1 && cTrack2);
  TASK_CHECK(cTrack1->StatePos ==
             aSegment.GetRelativePosition(GetChild<KaxCodecState>(g1).GetElementPosition()));
  TASK_CHECK(cTrack2->StatePos == 0);
  TASK_CHECK(cTrack1->BlockNumber == 2);
  TASK_CHECK(cTrack2->BlockNumber == 3);

  return 0;
}

// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
  {"inheritance", "state_inheritance_and_block_numbers", inheritance_basic},
  {"inheritance", "default_mode_unchanged",              inheritance_default_mode},
  {"relocation",  "rerender_relocates_all_addresses",    relocation_rerender},
  {"relocation",  "write_failure_then_retry",            relocation_write_failure_retry},
  {"readback",    "decode_position_out_of_order",        readback_decode_position},
  {"readback",    "wire_defaults_and_full_reparse",      readback_wire_defaults},
};

const size_t task_case_count =
  sizeof(task_cases) / sizeof(task_cases[0]);
