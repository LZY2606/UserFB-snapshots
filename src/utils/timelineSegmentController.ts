import { TimelineKeyframe } from '../models/timelineKeyframe';
import { TimelineRow } from '../models/timelineRow';
import { TimelineEventSource } from '../enums/timelineEventSource';
import {
  SegmentBounds,
  SegmentCandidate,
  SegmentEngine,
  SegmentPreviewResult,
  SegmentSnap,
  SegmentSnapshotEntry,
  TimelineSegment,
} from './timelineSegmentEngine';

interface SegmentHistoryEntry {
  changes: Array<{
    segment: TimelineSegment;
    before: { start: number; end: number };
    after: { start: number; end: number };
  }>;
}

interface ActiveGesture {
  /**
   * All segments captured from the press snapshot.
   */
  segments: TimelineSegment[];
  /**
   * Selected segment ids captured from the press snapshot.
   */
  selectedIds: Set<string>;
  /**
   * Timeline coordinate of the pointer press (mouse entry only).
   */
  pressVal: number | null;
  /**
   * Last applied feasible delta.
   */
  delta: number;
  /**
   * Last applied snap or null.
   */
  snap: SegmentSnap | null;
  /**
   * Last feasible candidate, initialized with the identity (delta 0) candidate.
   */
  lastCandidate: SegmentCandidate;
}

/**
 * Surface of the Timeline component used by the segment controller.
 */
export interface SegmentHost {
  _model: { rows: TimelineRow[] } | null;
  _options: { min?: number | null; max?: number | null; stepPx?: number; stepVal?: number } | null;
  valToPx(val: number): number;
  setSegmentKeyframeVal(keyframe: TimelineKeyframe, value: number, source: TimelineEventSource): void;
  redraw(): void;
}

/**
 * Orchestrates segment selection, ripple dragging, snapping and undo/redo.
 * Every preview is recomputed from the press snapshot; the model only ever
 * receives feasible candidate endpoints through the component's own
 * keyframe change transaction.
 */
export class TimelineSegmentController {
  private host: SegmentHost;
  private enabled = false;
  private snapPixels = 6;
  private selection = new Set<string>();
  private undoStack: SegmentHistoryEntry[] = [];
  private redoStack: SegmentHistoryEntry[] = [];
  private active: ActiveGesture | null = null;

  constructor(host: SegmentHost) {
    this.host = host;
  }

  isEnabled(): boolean {
    return this.enabled;
  }

  isActive(): boolean {
    return this.active !== null;
  }

  /**
   * Collect segments enforcing component, row and group min/max bounds.
   */
  private collect(): TimelineSegment[] {
    return SegmentEngine.collect(this.host._model, this.host._options);
  }

  /**
   * Cancel any running gesture without touching the (possibly replaced) model.
   */
  private abortActive(): void {
    this.active = null;
  }

  /**
   * Replacing the model cancels the gesture and clears selection and history,
   * so stale records can never be applied to a new model object.
   */
  onModelReplaced(): void {
    this.abortActive();
    this.selection.clear();
    this.undoStack = [];
    this.redoStack = [];
  }

  /**
   * Enable segment editing. Validates the current model first and throws
   * without changing anything when the segment rules are not satisfied.
   */
  enableSegmentEditing(options?: { snapPixels?: number } | null): void {
    const segments = this.collect();
    const snapPixels = options && typeof options.snapPixels === 'number' && Number.isFinite(options.snapPixels) ? options.snapPixels : 6;
    // Validation passed: only now flip the state.
    this.abortActive();
    this.selection.clear();
    this.undoStack = [];
    this.redoStack = [];
    this.enabled = true;
    this.snapPixels = snapPixels;
    this.syncKeyframeSelection(segments);
  }

  private requireEnabled(): void {
    if (!this.enabled) {
      throw new Error('Segment editing is not enabled. Call enableSegmentEditing first.');
    }
  }

  private requireInactive(): void {
    if (this.active) {
      throw new Error('Model and selection cannot be changed while a segment drag is active.');
    }
  }

  /**
   * Replace the segment selection. Locked or unknown ids are rejected.
   */
  setSegmentSelection(ids: string[]): void {
    this.requireEnabled();
    this.requireInactive();
    const list = Array.isArray(ids) ? ids : [];
    const segments = this.collect();
    const byId = new Map(segments.map((s) => [s.id, s]));
    const next = new Set<string>();
    for (const rawId of list) {
      const id = String(rawId);
      const segment = byId.get(id);
      if (!segment) {
        throw new Error(`Unknown segment id: ${id}.`);
      }
      if (segment.locked) {
        throw new Error(`Locked segment ${id} cannot be selected.`);
      }
      next.add(id);
    }
    this.selection = next;
    this.syncKeyframeSelection(segments);
  }

  private syncKeyframeSelection(segments: TimelineSegment[]): void {
    segments.forEach((segment) => {
      const selected = this.selection.has(segment.id);
      segment.startKf.selected = selected;
      segment.endKf.selected = selected;
    });
  }

  /**
   * Begin a programmatic segment drag.
   */
  beginSegmentDrag(id: string): void {
    this.beginInternal(String(id), null);
  }

  /**
   * Begin a drag started with the mouse, remembering the press time coordinate.
   */
  beginFromPointer(id: string, pressVal: number): void {
    this.beginInternal(String(id), pressVal);
  }

  private beginInternal(id: string, pressVal: number | null): void {
    this.requireEnabled();
    this.requireInactive();
    const segments = this.collect();
    const target = segments.find((s) => s.id === id);
    if (!target) {
      throw new Error(`Unknown segment id: ${id}.`);
    }
    if (target.locked) {
      throw new Error(`Locked segment ${id} cannot be dragged.`);
    }
    let selectedIds: Set<string>;
    if (this.selection.has(id)) {
      // Already selected: keep the whole current selection.
      selectedIds = new Set(this.selection);
    } else {
      // Unselected target becomes the only selection.
      selectedIds = new Set([id]);
      this.selection = new Set([id]);
      this.syncKeyframeSelection(segments);
    }
    for (const selectedId of selectedIds) {
      const segment = segments.find((s) => s.id === selectedId);
      if (!segment) {
        throw new Error(`Unknown segment id: ${selectedId}.`);
      }
      if (segment.locked) {
        throw new Error(`Locked segment ${selectedId} cannot be dragged.`);
      }
    }
    const identity = this.buildCandidate(segments, selectedIds, 0);
    if (!identity) {
      throw new Error('Segment drag cannot start from the current state.');
    }
    this.active = {
      segments,
      selectedIds,
      pressVal,
      delta: 0,
      snap: null,
      lastCandidate: identity,
    };
  }

  /**
   * Mouse move entry: delta is derived from the press time coordinate, so zoom
   * and horizontal scroll keep the pointer mapped to the same timeline place.
   */
  pointerMove(currentVal: number): SegmentPreviewResult {
    if (!this.active || this.active.pressVal === null) {
      throw new Error('No pointer driven segment drag is active.');
    }
    return this.previewSegmentDrag(currentVal - this.active.pressVal);
  }

  /**
   * Current pixels per timeline unit at the current zoom.
   */
  private pxPerUnit(): number {
    const px = Math.abs(this.host.valToPx(1) - this.host.valToPx(0));
    return px > 0 ? px : 1;
  }

  private boundsByRow(segments: TimelineSegment[]): Map<number, SegmentBounds> {
    const map = new Map<number, SegmentBounds>();
    const model = this.host._model;
    if (!model) {
      return map;
    }
    model.rows.forEach((row, rowIndex) => {
      map.set(rowIndex, SegmentEngine.getBounds(row, this.host._options));
    });
    return map;
  }

  private buildCandidate(segments: TimelineSegment[], selectedIds: Set<string>, delta: number): SegmentCandidate | null {
    const model = this.host._model;
    const rowCount = model?.rows.length || 0;
    return SegmentEngine.buildCandidate(segments, selectedIds, delta, this.boundsByRow(segments), rowCount);
  }

  private applyCandidate(candidate: SegmentCandidate): void {
    candidate.rows.forEach((rowPlacement) => {
      rowPlacement.segments.forEach((placement) => {
        const segment = placement.segment;
        this.host.setSegmentKeyframeVal(segment.startKf, placement.start, TimelineEventSource.User);
        this.host.setSegmentKeyframeVal(segment.endKf, placement.end, TimelineEventSource.User);
      });
    });
  }

  /**
   * Recompute the whole gesture for a delta relative to the press snapshot.
   * Snap candidates are tried first (with full ripple feasibility), then the
   * raw delta. Blocked previews keep the previous feasible preview untouched.
   */
  previewSegmentDrag(delta: number): SegmentPreviewResult {
    if (!this.active) {
      throw new Error('previewSegmentDrag called without an active segment drag.');
    }
    const active = this.active;
    const raw = this.buildCandidate(active.segments, active.selectedIds, delta);
    const candidates = SegmentEngine.snapCandidates(
      active.segments,
      active.selectedIds,
      delta,
      this.snapPixels,
      this.pxPerUnit(),
    );
    for (const candidate of candidates) {
      const snapped = this.buildCandidate(active.segments, active.selectedIds, candidate.delta);
      if (snapped) {
        this.applyCandidate(snapped);
        active.delta = candidate.delta;
        active.snap = candidate.snap;
        active.lastCandidate = snapped;
        this.host.redraw();
        return { blocked: false, delta: candidate.delta, snap: candidate.snap };
      }
    }
    if (raw) {
      this.applyCandidate(raw);
      active.delta = delta;
      active.snap = null;
      active.lastCandidate = raw;
      this.host.redraw();
      return { blocked: false, delta, snap: null };
    }
    // Nothing feasible: retain the last feasible preview.
    return { blocked: true, delta: active.delta, snap: active.snap };
  }

  /**
   * Finish the active drag. Cancel restores every press endpoint and records
   * no history; otherwise selected and passive moves become one history entry.
   */
  endSegmentDrag(cancel = false): SegmentPreviewResult | null {
    if (!this.active) {
      return null;
    }
    const active = this.active;
    if (cancel) {
      this.applyCandidate(this.buildCandidate(active.segments, active.selectedIds, 0) || active.lastCandidate);
      this.active = null;
      this.host.redraw();
      return { blocked: false, delta: 0, snap: null };
    }
    const entry = this.buildHistoryEntry(active);
    if (entry.changes.length > 0) {
      this.undoStack.push(entry);
      // A new commit clears the redo branch.
      this.redoStack = [];
    }
    const result = { blocked: false, delta: active.delta, snap: active.snap };
    this.active = null;
    this.host.redraw();
    return result;
  }

  private buildHistoryEntry(active: ActiveGesture): SegmentHistoryEntry {
    const pressById = new Map(active.segments.map((s) => [s.id, s]));
    const changes: SegmentHistoryEntry['changes'] = [];
    active.lastCandidate.rows.forEach((rowPlacement) => {
      rowPlacement.segments.forEach((placement) => {
        const press = pressById.get(placement.segment.id);
        if (!press) {
          return;
        }
        if (press.start !== placement.start || press.end !== placement.end) {
          changes.push({
            segment: placement.segment,
            before: { start: press.start, end: press.end },
            after: { start: placement.start, end: placement.end },
          });
        }
      });
    });
    return { changes };
  }

  private applyHistory(entry: SegmentHistoryEntry, endpoint: 'before' | 'after'): void {
    entry.changes.forEach((change) => {
      this.host.setSegmentKeyframeVal(change.segment.startKf, change[endpoint].start, TimelineEventSource.Programmatically);
      this.host.setSegmentKeyframeVal(change.segment.endKf, change[endpoint].end, TimelineEventSource.Programmatically);
    });
  }

  /**
   * Undo the last committed segment edit. Recorded endpoints are restored
   * exactly; snapping and ripple are not executed again.
   */
  undoSegmentEdit(): boolean {
    if (this.active) {
      this.endSegmentDrag(true);
    }
    const entry = this.undoStack.pop();
    if (!entry) {
      return false;
    }
    this.applyHistory(entry, 'before');
    this.redoStack.push(entry);
    this.host.redraw();
    return true;
  }

  /**
   * Redo the last undone segment edit.
   */
  redoSegmentEdit(): boolean {
    if (this.active) {
      this.endSegmentDrag(true);
    }
    const entry = this.redoStack.pop();
    if (!entry) {
      return false;
    }
    this.applyHistory(entry, 'after');
    this.undoStack.push(entry);
    this.host.redraw();
    return true;
  }

  /**
   * Expose the full segment state for tests and business code.
   */
  segmentSnapshot(): {
    active: boolean;
    delta: number;
    snap: SegmentSnap | null;
    undoDepth: number;
    redoDepth: number;
    segments: SegmentSnapshotEntry[];
  } {
    let segments: TimelineSegment[] = [];
    try {
      segments = this.collect();
    } catch {
      segments = [];
    }
    const entries: SegmentSnapshotEntry[] = segments
      .map((segment) => ({
        id: segment.id,
        row: segment.row,
        start: segment.start,
        end: segment.end,
        locked: segment.locked,
        selected: this.selection.has(segment.id),
      }))
      .sort((a, b) => a.row - b.row || SegmentEngine.compareId(a.id, b.id));
    return {
      active: this.active !== null,
      delta: this.active ? this.active.delta : 0,
      snap: this.active ? this.active.snap : null,
      undoDepth: this.undoStack.length,
      redoDepth: this.redoStack.length,
      segments: entries,
    };
  }
}
