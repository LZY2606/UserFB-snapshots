import { TimelineGroup, TimelineSegmentInfo } from '../models/timelineGroup';
import { TimelineKeyframe } from '../models/timelineKeyframe';
import { TimelineModel } from '../models/timelineModel';
import { TimelineRow } from '../models/timelineRow';
import { TimelineRanged } from '../models/timelineRanged';
import { TimelineUtils } from './timelineUtils';
/**
 * One segment discovered from a group carrying a {@link TimelineSegmentInfo} marker.
 * Segments are half open [start, end) intervals.
 */
export interface TimelineSegment {
  /**
   * Unique segment id (unique across the whole model).
   */
  id: string;
  /**
   * Whether the segment is locked.
   */
  locked: boolean;
  /**
   * Row index in the model.
   */
  row: number;
  /**
   * Start keyframe (smaller value).
   */
  startKf: TimelineKeyframe;
  /**
   * End keyframe (larger value).
   */
  endKf: TimelineKeyframe;
  /**
   * Start time.
   */
  start: number;
  /**
   * End time.
   */
  end: number;
  /**
   * Marked group model.
   */
  group: TimelineGroup;
}

/**
 * Candidate produced for one drag delta for every row of the model.
 */
export interface SegmentRowPlacement {
  /**
   * Row index.
   */
  row: number;
  /**
   * Segments placed at their new positions.
   */
  segments: Array<{ segment: TimelineSegment; start: number; end: number; moved: boolean }>;
}

/**
 * A fully computed, feasible drag candidate.
 */
export interface SegmentCandidate {
  /**
   * Applied time delta relative to the press snapshot.
   */
  delta: number;
  /**
   * Per row placements.
   */
  rows: SegmentRowPlacement[];
}

/**
 * Snap descriptor returned with a preview.
 */
export interface SegmentSnap {
  /**
   * Id of the moving (selected) segment whose edge is snapped.
   */
  movingId: string;
  /**
   * Edge of the moving segment: 'start' or 'end'.
   */
  movingEdge: 'start' | 'end';
  /**
   * Id of the guide (unselected) segment providing the rail.
   */
  guideId: string;
  /**
   * Edge of the guide segment: 'start' or 'end'.
   */
  guideEdge: 'start' | 'end';
}

/**
 * Result of a preview computation.
 */
export interface SegmentPreviewResult {
  /**
   * True when neither the raw delta nor any snap candidate is feasible and
   * the previous feasible preview is kept.
   */
  blocked: boolean;
  /**
   * Delta of the applied (feasible) candidate, or the raw requested delta when blocked.
   */
  delta: number;
  /**
   * Applied snap or null.
   */
  snap: SegmentSnap | null;
}

/**
 * Snapshot entry exposed by segmentSnapshot.
 */
export interface SegmentSnapshotEntry {
  id: string;
  row: number;
  start: number;
  end: number;
  locked: boolean;
  selected: boolean;
}

export interface SegmentBounds {
  min: number;
  max: number;
}

/**
 * Pure interval logic for marked groups (segments): validation, ripple
 * placement and snap candidate generation. No component state lives here.
 */
export class SegmentEngine {
  /**
   * Collect and validate every segment of a model.
   * Throws and leaves the model untouched when the segment rules are violated.
   */
  static collect(model: TimelineModel | null, optionBounds?: TimelineRanged | null): TimelineSegment[] {
    if (!model || !model.rows) {
      return [];
    }
    const segments: TimelineSegment[] = [];
    const ids = new Set<string>();
    model.rows.forEach((row: TimelineRow, rowIndex: number) => {
      if (!row || !row.keyframes) {
        return;
      }
      const groups = new Map<TimelineGroup, TimelineKeyframe[]>();
      row.keyframes.forEach((keyframe) => {
        const group = keyframe.group;
        if (group && typeof group === 'object' && (group as TimelineGroup).segment) {
          const list = groups.get(group as TimelineGroup) || [];
          list.push(keyframe);
          groups.set(group as TimelineGroup, list);
        }
      });
      groups.forEach((keyframes, group) => {
        const info = group.segment as TimelineSegmentInfo;
        if (!info || info.id === undefined || info.id === null || String(info.id).length === 0) {
          throw new Error('Segment id cannot be empty.');
        }
        const id = String(info.id);
        if (ids.has(id)) {
          throw new Error(`Duplicate segment id: ${id}.`);
        }
        ids.add(id);
        if (keyframes.length !== 2) {
          throw new Error(`Segment ${id} group must contain exactly two keyframes.`);
        }
        const values = keyframes.map((k) => k.val);
        if (!values.every((v) => typeof v === 'number' && Number.isFinite(v))) {
          throw new Error(`Segment ${id} endpoints must be finite numbers.`);
        }
        const low = Math.min(values[0], values[1]);
        const high = Math.max(values[0], values[1]);
        if (!(low < high)) {
          throw new Error(`Segment ${id} requires start < end.`);
        }
        const startKf = keyframes[0].val <= keyframes[1].val ? keyframes[0] : keyframes[1];
        const endKf = keyframes[0].val <= keyframes[1].val ? keyframes[1] : keyframes[0];
        segments.push({
          id,
          locked: info.locked === true,
          row: rowIndex,
          startKf,
          endKf,
          start: low,
          end: high,
          group,
        });
      });
    });

    // Initial same-track segments must not overlap (half open intervals) and
    // every segment has to respect the component/row min/max bounds.
    const byRow = new Map<number, TimelineSegment[]>();
    segments.forEach((segment) => {
      const list = byRow.get(segment.row) || [];
      list.push(segment);
      byRow.set(segment.row, list);
    });
    byRow.forEach((list, rowIndex) => {
      const row = model.rows[rowIndex];
      const sorted = [...list].sort((a, b) => a.start - b.start || SegmentEngine.compareId(a.id, b.id));
      for (let i = 1; i < sorted.length; i++) {
        if (sorted[i].start < sorted[i - 1].end) {
          throw new Error(`Overlapping segments on row ${rowIndex}.`);
        }
      }
      sorted.forEach((segment) => {
        const bounds = SegmentEngine.getBounds(row, optionBounds);
        if (segment.start < bounds.min || segment.end > bounds.max) {
          throw new Error(`Segment ${segment.id} exceeds row/component min/max bounds.`);
        }
      });
    });
    return segments;
  }

  /**
   * Effective min/max bounds for a segment on a row.
   * Component options bounds are merged first, then the row bounds.
   */
  static getBounds(row: TimelineRow, optionBounds?: TimelineRanged | null): SegmentBounds {
    const bounds = { min: Number.MIN_SAFE_INTEGER, max: Number.MAX_SAFE_INTEGER } as SegmentBounds;
    if (optionBounds) {
      TimelineUtils.setMinMax(bounds, optionBounds);
    }
    TimelineUtils.setMinMax(bounds, row);
    if (!TimelineUtils.isNumber(bounds.min)) {
      bounds.min = Number.MIN_SAFE_INTEGER;
    }
    if (!TimelineUtils.isNumber(bounds.max)) {
      bounds.max = Number.MAX_SAFE_INTEGER;
    }
    return bounds;
  }

  static compareId(a: string, b: string): number {
    return a < b ? -1 : a > b ? 1 : 0;
  }

  static compareEdge(a: 'start' | 'end', b: 'start' | 'end'): number {
    // start is ordered before end.
    if (a === b) {
      return 0;
    }
    return a === 'start' ? -1 : 1;
  }

  /**
   * Compute a feasible placement for one row given the selected segments moved by delta.
   * Returns null when the candidate is infeasible (out of bounds or a locked segment must move).
   */
  static placeRow(
    row: number,
    all: TimelineSegment[],
    selectedIds: Set<string>,
    delta: number,
    bounds: SegmentBounds,
  ): SegmentRowPlacement | null {
    const rowSegments = all.filter((s) => s.row === row);
    const selected = rowSegments
      .filter((s) => selectedIds.has(s.id))
      .map((s) => ({ segment: s, start: s.start + delta, end: s.end + delta }))
      .sort((a, b) => a.start - b.start || SegmentEngine.compareId(a.segment.id, b.segment.id));
    for (const item of selected) {
      if (item.start < bounds.min || item.end > bounds.max) {
        return null;
      }
    }
    const placedSelected = selected.map((item) => ({ start: item.start, end: item.end }));
    const remaining = rowSegments
      .filter((s) => !selectedIds.has(s.id))
      .sort((a, b) => a.start - b.start || SegmentEngine.compareId(a.id, b.id));

    const placedRest: Array<{ segment: TimelineSegment; start: number; end: number; moved: boolean }> = [];
    let prevEnd = Number.NEGATIVE_INFINITY;
    for (const segment of remaining) {
      const length = segment.end - segment.start;
      let candidateStart = Math.max(segment.start, prevEnd);
      // Resolve positive-length overlaps with every placed selected interval,
      // restarting the checks after each shift (cascade ripple to the right).
      // Every shift lands on a selected interval end, so it strictly advances
      // through the finite, sorted interval list and always terminates.
      let hasOverlap = true;
      while (hasOverlap) {
        hasOverlap = false;
        const candidateEnd = candidateStart + length;
        for (const interval of placedSelected) {
          // Half open intervals: touching endpoints are allowed.
          if (candidateStart < interval.end && interval.start < candidateEnd) {
            candidateStart = interval.end;
            hasOverlap = true;
            break;
          }
        }
      }
      const candidateEnd = candidateStart + length;
      if (candidateStart < bounds.min || candidateEnd > bounds.max) {
        return null;
      }
      if (candidateStart !== segment.start && segment.locked) {
        return null;
      }
      const placement = { segment, start: candidateStart, end: candidateEnd, moved: candidateStart !== segment.start };
      placedRest.push(placement);
      prevEnd = placement.end;
    }

    const segments: SegmentRowPlacement['segments'] = [];
    selected.forEach((item) => {
      segments.push({ segment: item.segment, start: item.start, end: item.end, moved: delta !== 0 });
    });
    placedRest.forEach((item) => segments.push(item));
    return { row, segments };
  }

  /**
   * Build a candidate for a raw delta across every row. Null when any row is infeasible.
   */
  static buildCandidate(
    segments: TimelineSegment[],
    selectedIds: Set<string>,
    delta: number,
    boundsByRow: Map<number, SegmentBounds>,
    rowCount: number,
  ): SegmentCandidate | null {
    const rows: SegmentRowPlacement[] = [];
    for (let row = 0; row < rowCount; row++) {
      const bounds = boundsByRow.get(row) || { min: Number.MIN_SAFE_INTEGER, max: Number.MAX_SAFE_INTEGER };
      const placement = SegmentEngine.placeRow(row, segments, selectedIds, delta, bounds);
      if (!placement) {
        return null;
      }
      rows.push(placement);
    }
    return { delta, rows };
  }

  /**
   * Deterministic ordering of snap descriptors for ties.
   * Guide row, guide id, guide edge (start before end), moving id, moving edge.
   */
  static compareSnap(a: SegmentSnap, b: SegmentSnap, rowById: Map<string, number>): number {
    const guideRowA = rowById.get(a.guideId) ?? 0;
    const guideRowB = rowById.get(b.guideId) ?? 0;
    if (guideRowA !== guideRowB) {
      return guideRowA - guideRowB;
    }
    let cmp = SegmentEngine.compareId(a.guideId, b.guideId);
    if (cmp !== 0) {
      return cmp;
    }
    cmp = SegmentEngine.compareEdge(a.guideEdge, b.guideEdge);
    if (cmp !== 0) {
      return cmp;
    }
    cmp = SegmentEngine.compareId(a.movingId, b.movingId);
    if (cmp !== 0) {
      return cmp;
    }
    return SegmentEngine.compareEdge(a.movingEdge, b.movingEdge);
  }

  /**
   * Generate every snap candidate within snapPixels, sorted by screen distance and
   * deterministic tie breakers. Each candidate still has to pass full feasibility.
   */
  static snapCandidates(
    segments: TimelineSegment[],
    selectedIds: Set<string>,
    delta: number,
    snapPixels: number,
    pxPerUnit: number,
  ): Array<{ delta: number; distance: number; snap: SegmentSnap }> {
    const selected = segments.filter((s) => selectedIds.has(s.id));
    const guides = segments.filter((s) => !selectedIds.has(s.id));
    const rowById = new Map<string, number>();
    segments.forEach((s) => rowById.set(s.id, s.row));
    const tolerance = snapPixels / Math.max(pxPerUnit, 1e-9);
    const map = new Map<number, { distance: number; snap: SegmentSnap }>();
    selected.forEach((moving) => {
      (['start', 'end'] as const).forEach((movingEdge) => {
        const movingBase = movingEdge === 'start' ? moving.start : moving.end;
        guides.forEach((guide) => {
          (['start', 'end'] as const).forEach((guideEdge) => {
            const guideVal = guideEdge === 'start' ? guide.start : guide.end;
            const correction = guideVal - (movingBase + delta);
            if (correction === 0 || Math.abs(correction) > tolerance) {
              return;
            }
            const candidateDelta = delta + correction;
            const distance = Math.abs(correction) * pxPerUnit;
            const snap: SegmentSnap = {
              movingId: moving.id,
              movingEdge,
              guideId: guide.id,
              guideEdge,
            };
            const existing = map.get(candidateDelta);
            if (!existing || SegmentEngine.compareSnap(snap, existing.snap, rowById) < 0 || distance < existing.distance) {
              map.set(candidateDelta, { distance, snap });
            }
          });
        });
      });
    });
    return [...map.entries()]
      .map(([candidateDelta, value]) => ({ delta: candidateDelta, distance: value.distance, snap: value.snap }))
      .sort((a, b) => {
        if (a.distance !== b.distance) {
          return a.distance - b.distance;
        }
        return SegmentEngine.compareSnap(a.snap, b.snap, rowById);
      });
  }
}
