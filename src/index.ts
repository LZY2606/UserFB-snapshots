export {Change, diff, presentableDiff, diffIsPrecise, DiffConfig} from "./diff"

export {getChunks, goToNextChunk, goToPreviousChunk} from "./merge"

export {MergeConfig, DirectMergeConfig, MergeView} from "./mergeview"

export {
  BaseConflict,
  ConflictAnalysis,
  analyzeBaseConflicts,
  BaseConflictController,
  BaseConflictField,
  setBaseConflicts,
  decorateBaseConflicts
} from "./conflicts"

export {unifiedMergeView, acceptChunk, rejectChunk, getOriginalDoc,
        originalDocChangeEffect, updateOriginalDoc} from "./unified"

export {uncollapseUnchanged, mergeViewSiblings} from "./deco"

export {Chunk} from "./chunk"
