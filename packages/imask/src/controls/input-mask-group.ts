import { type Selection } from '../core/utils';
import createMask, { type FactoryArg, type FactoryReturnMasked } from '../masked/factory';
import Masked from '../masked/base';
import type PatternBlock from '../masked/pattern/block';
import MaskElement from './mask-element';
import HTMLInputMaskElement, { type InputElement } from './html-input-mask-element';
import HTMLContenteditableMaskElement from './html-contenteditable-mask-element';
import InputHistory, { type InputHistoryState } from './input-history';
import IMask from '../core/holder';


/** Stable id of a fragment (one box) inside a {@link InputMaskGroup} */
export
type MaskGroupSegmentId = string;

/** Element accepted by a group view: a {@link MaskElement}, a native input/textarea or any HTMLElement */
export
type InputMaskGroupElement = MaskElement | InputElement | HTMLElement;

/** Listener for group level events (`accept`/`complete`) */
export
type InputMaskGroupEventListener = (e?: Event) => void;

/**
 * Selection expressed in **logical token boundaries** of the shared model.
 *
 * `start`/`end` are ordinals of editable token slots (see {@link MaskGroupSegmentOptions.start}).
 * Boundary `k` sits between token slot `k - 1` and `k`, so the coordinates survive
 * mask rebuilds that add/remove optional blocks as long as the referenced tokens keep their order.
 */
export
type GroupTokenSelection = {
  viewId: MaskGroupSegmentId | null;
  start: number;
  end: number;
};

/** One view definition: a stable fragment id plus a half-open range of model token slots */
export
type MaskGroupSegmentOptions = {
  /** Stable fragment id, used to bind an input box and to keep selection anchors across re-renders */
  id: MaskGroupSegmentId;
  /** First logical token slot ordinal of the shared model owned by this fragment (inclusive) */
  start: number;
  /** Last logical token slot ordinal (exclusive); values beyond the current token count are clamped */
  end: number;
  /** Optional element bound to this fragment (can also be attached later via {@link InputMaskGroup.addView}) */
  el?: InputMaskGroupElement;
};

/** Options for {@link InputMaskGroup} */
export
type InputMaskGroupOptions<Opts extends FactoryArg = Record<string, unknown>> = {
  /** Mask options for the single shared model (ignored when `masked` is provided) */
  mask?: Opts;
  /** An existing shared {@link Masked} model to edit together with all views */
  masked?: FactoryReturnMasked<Opts> | Masked;
  /** Fragment definitions with stable ids and model token ranges */
  segments: Array<MaskGroupSegmentOptions>;
  /** Elements keyed by segment id (alternative to `segments[].el`) */
  views?: Record<MaskGroupSegmentId, InputMaskGroupElement>;
  /** Enable the shared group history (default: true) */
  history?: boolean;
};

/** Snapshot stored in the group history: per-fragment texts plus the logical selection anchor */
export
type InputMaskGroupHistoryState = {
  segments: Record<MaskGroupSegmentId, string>;
  anchor: GroupTokenSelection | null;
};


/** One flattened editable token slot of the shared (pattern-like) model */
type TokenSlot = {
  /** Global ordinal among all editable token slots of the model */
  ordinal: number;
  /** Current actual user char(s) of the slot (empty when unfilled); fixed separators are not slots */
  char: string;
  /** Start position of the slot glyph in `masked.displayValue` */
  displayStart: number;
  /** Display width of the slot glyph (0 for collapsed lazy empty slots) */
  displayLen: number;
  /** Index of the owning top-level pattern block (for separator reconciliation) */
  topIndex: number;
  /** Block owning the slot (PatternInputDefinition or compatible) */
  block: PatternBlock | any;
};

/** Runtime fragment state */
type SegmentRuntime = {
  id: MaskGroupSegmentId;
  start: number;
  end: number;
  slots: TokenSlot[];
  text: string;
  view?: GroupView;
};

/** Runtime bound view (one input box) */
type GroupView = {
  id: MaskGroupSegmentId;
  segment: SegmentRuntime;
  el: MaskElement;
  raw: any;
  /** Last known selection in the box's local coordinates (saved before the edit) */
  selection: Selection;
  /** Last rendered box value */
  lastValue: string;
  pasteHandler?: (e: ClipboardEvent) => void;
};


/**
 * Adapter that splits one masked product string into several input boxes.
 *
 * All boxes edit the **same** {@link Masked} model and the **same** mask value:
 * the caller defines views by stable segment ids and half-open ranges of the model's
 * logical token slots. Each box only renders the chars of its own range; fixed
 * separators stay owned by the model and are never copied into box values.
 *
 * The controller owns a single {@link InputHistory} for the whole group, emits
 * `accept`/`complete` at most once per group operation and routes every update
 * (typing, paste, boundary navigation, mask switches, external `typedValue`)
 * through one unified refresh path.
 */
export default
class InputMaskGroup<Opts extends FactoryArg = Record<string, unknown>> {
  /** Shared masked model edited by every view */
  declare masked: FactoryReturnMasked<Opts>;

  /** Fragment definitions in configuration order */
  declare _segments: SegmentRuntime[];
  declare _views: Map<MaskGroupSegmentId, GroupView>;
  declare _listeners: Record<string, Array<InputMaskGroupEventListener>>;
  declare _layout: TokenSlot[];
  declare _anchor: GroupTokenSelection | null;
  declare _activeId: MaskGroupSegmentId | null;
  declare _signature: string;
  declare _lastModelValue: string;
  declare _historyChanging: boolean;
  declare _historyEnabled: boolean;

  /** Shared undo/redo history for the whole group */
  declare history: InputHistory;

  constructor (opts: InputMaskGroupOptions<Opts>) {
    if (!opts || !Array.isArray(opts.segments) || !opts.segments.length) {
      throw new Error('InputMaskGroup: at least one segment with {id, start, end} is required');
    }

    this.masked = (opts.masked ?? createMask(opts.mask as Opts)) as FactoryReturnMasked<Opts>;
    this._segments = opts.segments.map(s => ({
      id: s.id,
      start: s.start,
      end: s.end,
      slots: [],
      text: '',
    }));
    this._views = new Map();
    this._listeners = {};
    this._layout = [];
    this._anchor = null;
    this._activeId = null;
    this._signature = '';
    this._lastModelValue = this.masked.value;
    this._historyChanging = false;
    this._historyEnabled = opts.history !== false;
    this.history = new InputHistory();

    this._wrapAndBindInitialViews(opts);

    // initial unified refresh + baseline history state (no events are fired)
    this._renderAll();
    this._signature = this._segmentSignature();
    this._lastModelValue = this.masked.value;
    this._pushHistory();
  }

  /**
   * Creates a group from options (same as `new InputMaskGroup(opts)`).
   * Also exposed as `IMask.createInputMaskGroup(opts)` and `IMask.InputMaskGroup.create(opts)`.
   */
  static create<Opts extends FactoryArg = Record<string, unknown>> (opts: InputMaskGroupOptions<Opts>): InputMaskGroup<Opts> {
    return new InputMaskGroup<Opts>(opts);
  }

  /** Current full masked display value (separators included, owned by the model) */
  get value (): string {
    return this.masked.value;
  }
  set value (str: string) {
    if (this.masked.value === str) return;
    this.masked.value = str;
    this._renderAll();
    this._afterMutation();
  }

  /** Unmasked value of the shared model (all logical token chars in order) */
  get unmaskedValue (): string {
    return this.masked.unmaskedValue;
  }
  set unmaskedValue (str: string) {
    if (this.masked.unmaskedValue === str) return;
    this.masked.unmaskedValue = str;
    this._renderAll();
    this._afterMutation();
  }

  /** Typed value of the shared model; external updates go through the same refresh path */
  get typedValue (): FactoryReturnMasked<Opts>['typedValue'] {
    return this.masked.typedValue;
  }
  set typedValue (val: FactoryReturnMasked<Opts>['typedValue']) {
    if (this.masked.typedValueEquals(val)) return;
    this.masked.typedValue = val;
    this._renderAll();
    this._afterMutation();
  }

  /** Full display value of the shared model */
  get displayValue (): string {
    return this.masked.displayValue;
  }

  /** Ordered segment runtimes (configuration order) */
  get segments (): ReadonlyArray<{ id: string; start: number; end: number; text: string }> {
    return this._segments;
  }

  /** Currently active (focused / last edited) segment id */
  get activeId (): MaskGroupSegmentId | null {
    return this._activeId;
  }

  /** Adds (or re-adds) a box element for a stable segment id. Never pushes history. */
  addView (id: MaskGroupSegmentId, el: InputMaskGroupElement): GroupView {
    const segment = this._segments.find(s => s.id === id);
    if (!segment) throw new Error(`InputMaskGroup: unknown segment id "${id}"`);

    // re-adding an id first tears down the previous binding without touching history
    this.removeView(id);

    const wrapped = this._wrapElement(el);
    const view: GroupView = {
      id,
      segment,
      el: wrapped.el,
      raw: wrapped.raw,
      selection: { start: 0, end: 0 },
      lastValue: '',
    };

    wrapped.el.bindEvents({
      selectionChange: (e?: Event) => this._onSelectionChange(view, e),
      input: (e?: Event) => this._onInput(view, e as InputEvent),
      drop: (e?: Event) => this._onDrop(e),
      click: (e?: Event) => this._onClick(view, e),
      focus: (e?: Event) => this._onFocus(view, e),
      commit: () => this._onCommit(view),
      undo: (e?: Event) => this._onUndo(e),
      redo: (e?: Event) => this._onRedo(e),
    });

    if (view.raw && typeof view.raw.addEventListener === 'function') {
      view.pasteHandler = (e: ClipboardEvent) => this._onPaste(view, e);
      view.raw.addEventListener('paste', view.pasteHandler);
    }

    this._views.set(id, view);
    segment.view = view;

    // sync only this view from the shared model through the unified path
    this._rebuildLayout();
    this._renderView(segment);
    return view;
  }

  /** Unbinds and drops a box for a segment id. Never pushes history or fires events. */
  removeView (id: MaskGroupSegmentId): void {
    const view = this._views.get(id);
    if (!view) return;

    try { view.el.unbindEvents(); } catch {}
    if (view.pasteHandler && view.raw && typeof view.raw.removeEventListener === 'function') {
      view.raw.removeEventListener('paste', view.pasteHandler);
    }

    this._views.delete(id);
    const segment = this._segments.find(s => s.id === id);
    if (segment && segment.view === view) segment.view = undefined;
    if (this._activeId === id) this._activeId = null;
  }

  /** Returns the bound view runtime for a segment id */
  getView (id: MaskGroupSegmentId): GroupView | undefined {
    return this._views.get(id);
  }

  /** Programmatically focuses a box and places the caret at a local edge (`start`/`end`) */
  focusView (id: MaskGroupSegmentId, position: 'start' | 'end' = 'end'): void {
    const segment = this._segments.find(s => s.id === id);
    const view = segment?.view;
    if (!segment || !view) return;

    if (view.raw && typeof view.raw.focus === 'function') view.raw.focus();
    const local = position === 'start' ? 0 : segment.text.length;
    const boundary = position === 'start' ? this._segmentStartBoundary(segment) : this._segmentEndBoundary(segment);
    this._anchor = { viewId: id, start: boundary, end: boundary };
    view.el.select(local, local);
    view.selection = { start: local, end: local };
    this._activeId = id;
  }

  /**
   * Projects arbitrary text into the shared model as one group operation.
   *
   * A complete string containing model fixed separators is resolved through the
   * shared mask (separators and all ranges are handled by the model); a plain
   * fragment-only string replaces just the source segment's token range.
   */
  pasteText (text: string, viewId?: MaskGroupSegmentId, event?: Event): void {
    const segment = (viewId && this._segments.find(s => s.id === viewId)) || this._orderedSegments()[0];
    if (!segment) return;

    this._activeId = segment.id;
    const view = segment.view;
    const fixedChars = this._collectFixedChars();
    const isFullString = fixedChars.some(ch => text.indexOf(ch) >= 0);

    if (isFullString) {
      // one model edit for the whole cross-fragment string
      this.masked.resolve(text, { input: true, raw: true });
      this._rebuildLayout();
      this._anchor = { viewId: segment.id, start: this._segmentEndBoundary(segment), end: this._segmentEndBoundary(segment) };
      this._renderViews();
      if (view) {
        if (view.raw && typeof view.raw.focus === 'function') view.raw.focus();
        view.el.select(segment.text.length, segment.text.length);
        view.selection = { start: segment.text.length, end: segment.text.length };
      }
    } else {
      this._projectSegmentText(segment, text);
      this._rebuildLayout();
      const endBoundary = this._localPosToBoundary(segment, segment.text.length);
      this._anchor = { viewId: segment.id, start: endBoundary, end: endBoundary };
      this._renderViews();
      if (view) {
        if (view.raw && typeof view.raw.focus === 'function') view.raw.focus();
        view.el.select(segment.text.length, segment.text.length);
        view.selection = { start: segment.text.length, end: segment.text.length };
      }
    }

    this._afterMutation(event);
  }

  /** Updates shared mask options (e.g. switching a dynamic/optional block mask). Same refresh path. */
  updateOptions (opts: Record<string, any>): void {
    if (!opts) return;
    const { mask, ...restOpts } = opts;

    const updateMask = mask != null && !this.masked.maskEquals(mask);
    const updateOpts = Object.keys(restOpts).length > 0 && this.masked.optionsIsChanged(restOpts);

    if (updateMask) this.masked.updateOptions({ mask, ...restOpts } as any);
    else if (updateOpts) this.masked.updateOptions(restOpts as any);

    if (updateMask || updateOpts) {
      // configuration change: re-project through the unified refresh, keep logical anchor, no history step
      this._renderAll();
      this._afterMutation(undefined, { push: false });
    }
  }

  /** Re-renders every box from the shared model and re-syncs the logical selection anchor */
  refresh (): void {
    this._renderAll();
  }

  /** One group-level undo step */
  undo (): InputMaskGroupHistoryState | undefined {
    const state = this.history.undo() as unknown as InputMaskGroupHistoryState | undefined;
    if (state) this._applyHistoryState(state);
    return state;
  }

  /** One group-level redo step */
  redo (): InputMaskGroupHistoryState | undefined {
    const state = this.history.redo() as unknown as InputMaskGroupHistoryState | undefined;
    if (state) this._applyHistoryState(state);
    return state;
  }

  /** Adds a group event listener (`accept`/`complete`) */
  on (ev: string, handler: InputMaskGroupEventListener): this {
    if (!this._listeners[ev]) this._listeners[ev] = [];
    this._listeners[ev].push(handler);
    return this;
  }

  /** Removes a group event listener */
  off (ev: string, handler?: InputMaskGroupEventListener): this {
    const listeners = this._listeners[ev];
    if (!listeners) return this;
    if (!handler) {
      delete this._listeners[ev];
      return this;
    }
    const index = listeners.indexOf(handler);
    if (index >= 0) listeners.splice(index, 1);
    return this;
  }

  /** Unbinds all boxes and listeners */
  destroy (): void {
    for (const id of [...this._views.keys()]) this.removeView(id);
    this._listeners = {};
    this.history.clear();
  }


  // ---------------------------------------------------------------------------
  // construction / wiring
  // ---------------------------------------------------------------------------

  private _wrapAndBindInitialViews (opts: InputMaskGroupOptions<Opts>): void {
    for (const segment of this._segments) {
      const el = opts.segments.find(s => s.id === segment.id)?.el;
      if (el) this.addView(segment.id, el);
    }
    if (opts.views) {
      for (const [id, el] of Object.entries(opts.views)) this.addView(id, el);
    }
  }

  private _wrapElement (el: InputMaskGroupElement): { el: MaskElement; raw: any } {
    if (el instanceof MaskElement) {
      return { el, raw: (el as any).input ?? el };
    }

    const anyEl = el as any;
    if (anyEl.isContentEditable && anyEl.tagName !== 'INPUT' && anyEl.tagName !== 'TEXTAREA') {
      const wrapped = new HTMLContenteditableMaskElement(anyEl as HTMLElement);
      return { el: wrapped, raw: wrapped.input };
    }

    const wrapped = new HTMLInputMaskElement(el as InputElement);
    return { el: wrapped, raw: wrapped.input };
  }

  // ---------------------------------------------------------------------------
  // model token layout
  // ---------------------------------------------------------------------------

  /** Flattens the shared pattern-like model into ordered editable token slots */
  private _buildSlots (): TokenSlot[] {
    const slots: TokenSlot[] = [];
    const pattern: any = (this.masked as any)._blocks ? this.masked : (this.masked as any).currentMask;
    const blocks: PatternBlock[] | undefined = pattern?._blocks;
    if (!Array.isArray(blocks)) return slots;

    const walk = (bs: Array<PatternBlock | any>, baseDisplay: number, topIndex?: number): void => {
      let display = baseDisplay;
      bs.forEach((block, bi) => {
        const blockTopIndex = topIndex === undefined ? bi : topIndex;
        const displayLen = typeof block.displayValue === 'string' ? block.displayValue.length : 0;
        const children = block._blocks;

        if (Array.isArray(children)) {
          // nested pattern / repeat block: descend while keeping global display offsets
          walk(children, display, blockTopIndex);
        } else if (!block.isFixed) {
          slots.push({
            ordinal: slots.length,
            char: typeof block.unmaskedValue === 'string' ? block.unmaskedValue : '',
            displayStart: display,
            displayLen,
            topIndex: blockTopIndex,
            block,
          });
        }

        display += displayLen;
      });
    };

    walk(blocks, 0);
    return slots;
  }

  /**
   * Ensures fixed separator blocks lying inside a fragment's block span keep their
   * model-owned chars (e.g. the separator of an optional suffix inside the last box).
   */
  private _reconcileFixedBlocks (segment: SegmentRuntime): void {
    const pattern: any = (this.masked as any)._blocks ? this.masked : (this.masked as any).currentMask;
    const blocks: Array<any> | undefined = pattern?._blocks;
    if (!Array.isArray(blocks) || !segment.slots.length) return;

    const indices = segment.slots.map(s => s.topIndex);
    const from = Math.min(...indices);
    const to = Math.max(...indices);
    for (let bi = from; bi <= to; ++bi) {
      const block = blocks[bi];
      if (block?.isFixed && typeof block._appendPlaceholder === 'function') {
        block._appendPlaceholder();
      }
    }
  }

  /** Rebuilds the token layout and updates each fragment's slot range/text (no DOM writes) */
  private _rebuildLayout (): void {
    this._layout = this._buildSlots();
    for (const segment of this._segments) {
      segment.slots = this._layout.filter(s => s.ordinal >= segment.start && s.ordinal < segment.end);
      segment.text = segment.slots.map(s => s.char).join('');
    }
  }

  /** Unified refresh: recompute layout and write every box from the shared model */
  private _renderAll (): void {
    this._rebuildLayout();
    this._renderViews();
  }

  /** Writes every box value from the current fragment texts and syncs the anchored selection */
  private _renderViews (): void {
    for (const segment of this._segments) this._renderView(segment);
  }

  /** Writes one box value from its fragment text and syncs its selection when focused */
  private _renderView (segment: SegmentRuntime): void {
    const view = segment.view;
    if (!view) return;

    if (view.el.value !== segment.text) view.el.value = segment.text;
    view.lastValue = segment.text;

    if (this._anchor && this._anchor.viewId === segment.id && view.el.isActive) {
      const start = this._boundaryToLocal(segment, this._anchor.start);
      const end = this._boundaryToLocal(segment, this._anchor.end);
      view.el.select(start, end);
      view.selection = { start, end };
    }
  }

  private _orderedSegments (): SegmentRuntime[] {
    return [...this._segments].sort((a, b) => a.start - b.start);
  }

  private _segmentOrderIndex (segment: SegmentRuntime): number {
    return this._orderedSegments().indexOf(segment);
  }

  private _segmentStartBoundary (segment: SegmentRuntime): number {
    return segment.slots.length ? segment.slots[0].ordinal : segment.start;
  }

  private _segmentEndBoundary (segment: SegmentRuntime): number {
    return segment.slots.length ? segment.slots[segment.slots.length - 1].ordinal + 1 : segment.end;
  }

  /** Maps a local caret position in a box text to a global token boundary ordinal */
  private _localPosToBoundary (segment: SegmentRuntime, localPos: number): number {
    const slots = segment.slots;
    if (!slots.length) return segment.start;
    if (localPos <= 0) return slots[0].ordinal;

    let consumed = 0;
    for (const slot of slots) {
      const len = slot.char.length;
      if (len === 0) continue;
      if (localPos <= consumed + len) return slot.ordinal + 1;
      consumed += len;
    }
    return slots[slots.length - 1].ordinal + 1;
  }

  /** Maps a global token boundary ordinal to a local caret position in the box text */
  private _boundaryToLocal (segment: SegmentRuntime, boundary: number): number {
    let local = 0;
    for (const slot of segment.slots) {
      if (slot.ordinal < boundary) local += slot.char.length;
    }
    return local;
  }

  private _collectFixedChars (): string[] {
    const pattern: any = (this.masked as any)._blocks ? this.masked : (this.masked as any).currentMask;
    const chars: string[] = [];
    for (const block of (pattern?._blocks ?? []) as Array<any>) {
      if (block?.isFixed && typeof block.char === 'string' && chars.indexOf(block.char) < 0) {
        chars.push(block.char);
      }
    }
    return chars;
  }

  private _segmentSignature (): string {
    return this._segments.map(s => `${s.id}=${s.text}`).join('|');
  }

  // ---------------------------------------------------------------------------
  // model projection
  // ---------------------------------------------------------------------------

  /**
   * Projects a full fragment text into exactly this segment's token slots.
   * Only the segment's own blocks are touched; separators and other fragments stay intact.
   * Chars are validated by the shared model blocks, so invalid input is rejected
   * and the following unified refresh reverts the box to the accepted text.
   */
  private _projectSegmentText (segment: SegmentRuntime, text: string): void {
    const slots = segment.slots;

    // clear the segment's existing token slots (also clears placeholder/filled flags)
    for (const slot of slots) {
      const block = slot.block;
      if (block && typeof block.remove === 'function') {
        block.remove(0, (block.value?.length ?? 1) || 1);
      }
    }

    // write the attempted text char by char into the segment's slots
    let ci = 0;
    for (const slot of slots) {
      if (ci >= text.length) break;
      const ch = text[ci];
      ci += 1;

      const block = slot.block;
      if (!block) continue;
      let details: any;
      if (typeof block._appendChar === 'function') {
        details = block._appendChar(ch, { input: true, raw: true });
      } else if (typeof block.append === 'function') {
        details = block.append(ch, { input: true, raw: true });
      }
      // invalid chars yield no inserted value; the model already rolled the block back
      if (details && !details.inserted && !details.rawInserted) {
        // keep slot empty; subsequent chars still flow into their own slots
      }
    }

    // keep model-owned fixed separators inside this fragment's span in sync
    this._reconcileFixedBlocks(segment);

    if (typeof (this.masked as any).doCommit === 'function') this.masked.doCommit();
  }

  // ---------------------------------------------------------------------------
  // history
  // ---------------------------------------------------------------------------

  private _snapshotHistoryState (): InputMaskGroupHistoryState {
    const segments: Record<MaskGroupSegmentId, string> = {};
    for (const segment of this._segments) segments[segment.id] = segment.text;
    return { segments, anchor: this._anchor ? { ...this._anchor } : null };
  }

  private _pushHistory (): void {
    if (!this._historyEnabled || this._historyChanging) return;
    this.history.push(this._snapshotHistoryState() as unknown as InputHistoryState);
  }

  private _applyHistoryState (state: InputMaskGroupHistoryState): void {
    this._historyChanging = true;
    try {
      for (const segment of this._segments) {
        this._projectSegmentText(segment, state.segments?.[segment.id] ?? '');
      }
      this._anchor = state.anchor ? { ...state.anchor } : null;
      this._renderAll();

      // restore focus/selection to the anchored box (group undo/redo is whole-group)
      if (this._anchor?.viewId) {
        const segment = this._segments.find(s => s.id === this._anchor!.viewId);
        const view = segment?.view;
        if (segment && view) {
          const start = this._boundaryToLocal(segment, this._anchor.start);
          const end = this._boundaryToLocal(segment, this._anchor.end);
          if (view.raw && typeof view.raw.focus === 'function') view.raw.focus();
          view.el.select(start, end);
          view.selection = { start, end };
          this._activeId = segment.id;
        }
      }

      this._fireChangeEvents();
    } finally {
      this._historyChanging = false;
    }
  }

  // ---------------------------------------------------------------------------
  // events
  // ---------------------------------------------------------------------------

  private _fireEvent (ev: string, e?: Event): void {
    const listeners = this._listeners[ev];
    if (!listeners) return;
    listeners.slice().forEach(l => l(e));
  }

  /** Fires `accept` once for the group and `complete` once when the shared model is complete */
  private _fireChangeEvents (e?: Event): void {
    this._fireEvent('accept', e);
    if (this.masked.isComplete) this._fireEvent('complete', e);
  }

  /** Common post-mutation step: change detection, group events and one history entry */
  private _afterMutation (e?: Event, opts: { push?: boolean } = {}): void {
    const signature = this._segmentSignature();
    const changed = signature !== this._signature || this.masked.value !== this._lastModelValue;
    this._signature = signature;
    this._lastModelValue = this.masked.value;

    if (changed) this._fireChangeEvents(e);
    if (opts.push !== false) this._pushHistory();
  }

  private _saveViewSelection (view: GroupView): void {
    view.selection = {
      start: view.el.selectionStart,
      end: view.el.selectionEnd,
    };
  }

  private _onFocus (view: GroupView): void {
    this._activeId = view.id;
    this._saveViewSelection(view);
  }

  private _onClick (view: GroupView): void {
    this._activeId = view.id;
    this._saveViewSelection(view);
    // a click places the caret: keep the logical anchor aligned to the clicked token
    const start = this._localPosToBoundary(view.segment, view.selection.start);
    const end = this._localPosToBoundary(view.segment, view.selection.end);
    this._anchor = { viewId: view.id, start, end };
  }

  /** blur / change commit */
  private _onCommit (view: GroupView): void {
    this._saveViewSelection(view);
    if (typeof this.masked.doCommit === 'function') this.masked.doCommit();
    this._renderAll();
  }

  private _onDrop (e: Event): void {
    e.preventDefault();
    e.stopPropagation();
  }

  private _onPaste (view: GroupView, e: ClipboardEvent): void {
    const text =
      e.clipboardData?.getData('text') ??
      (e as any).dataTransfer?.getData('text') ??
      '';
    if (!text) return;
    e.preventDefault();
    this.pasteText(text, view.id, e);
  }

  /**
   * Input event from one box: the box only carries its own fragment text,
   * the edit is projected into the shared model and every view is refreshed together.
   */
  private _onInput (view: GroupView, e?: InputEvent): void {
    this._activeId = view.id;

    // selection reported by the browser/mock in the attempted (pre-refresh) local text
    const localSelection: Selection = {
      start: view.el.selectionStart,
      end: view.el.selectionEnd,
    };

    // project the attempted fragment text into the single shared model
    this._projectSegmentText(view.segment, view.el.value);

    // rebuild token mapping so the caret anchor follows logical tokens
    this._rebuildLayout();
    const anchorStart = this._localPosToBoundary(view.segment, localSelection.start);
    const anchorEnd = this._localPosToBoundary(view.segment, localSelection.end);
    this._anchor = { viewId: view.id, start: anchorStart, end: anchorEnd };

    // unified refresh of all boxes + selection sync
    this._renderViews();
    this._afterMutation(e);
  }

  /**
   * Keydown bridge callback (fired by the element bridge before the default action).
   * Handles cross-fragment arrow navigation and boundary deletion in token order.
   */
  private _onSelectionChange (view: GroupView, e?: Event): void {
    this._saveViewSelection(view);

    const keyEvent = e as KeyboardEvent | undefined;
    if (!keyEvent || keyEvent.type !== 'keydown') return;
    if (keyEvent.defaultPrevented || keyEvent.isComposing) return;

    const { key } = keyEvent;
    const start = view.el.selectionStart;
    const end = view.el.selectionEnd;
    const collapsed = start === end;
    const orderIndex = this._segmentOrderIndex(view.segment);
    const ordered = this._orderedSegments();
    const previous = orderIndex > 0 ? ordered[orderIndex - 1] : undefined;
    const next = orderIndex < ordered.length - 1 ? ordered[orderIndex + 1] : undefined;

    if (key === 'ArrowLeft' && collapsed && start === 0 && previous) {
      keyEvent.preventDefault();
      this._navigateToSegment(previous.id, 'end');
      return;
    }

    if (key === 'ArrowRight' && collapsed && end >= view.el.value.length && next) {
      keyEvent.preventDefault();
      this._navigateToSegment(next.id, 'start');
      return;
    }

    if (key === 'Backspace' && collapsed && start === 0 && previous) {
      keyEvent.preventDefault();
      this._boundaryBackspace(view, previous);
      return;
    }

    if (key === 'Delete' && collapsed && end >= view.el.value.length && next) {
      keyEvent.preventDefault();
      this._boundaryDelete(view, next);
    }
  }

  /** Moves focus/selection across fragments following the same logical token order */
  private _navigateToSegment (id: MaskGroupSegmentId, edge: 'start' | 'end'): void {
    const segment = this._segments.find(s => s.id === id);
    const view = segment?.view;
    if (!segment || !view) return;

    if (view.raw && typeof view.raw.focus === 'function') view.raw.focus();

    const local = edge === 'start' ? 0 : segment.text.length;
    const boundary = edge === 'start' ? this._segmentStartBoundary(segment) : this._segmentEndBoundary(segment);
    this._anchor = { viewId: id, start: boundary, end: boundary };
    view.el.select(local, local);
    view.selection = { start: local, end: local };
    this._activeId = id;
  }

  /** Backspace at the left edge of a fragment: remove the previous fragment's last token and hand caret over */
  private _boundaryBackspace (currentView: GroupView, previous: SegmentRuntime): void {
    const targetSlot = [...previous.slots].reverse().find(s => s.char.length > 0);
    if (targetSlot && targetSlot.block && typeof targetSlot.block.remove === 'function') {
      targetSlot.block.remove(0, 1);
      if (typeof this.masked.doCommit === 'function') this.masked.doCommit();
    }

    this._rebuildLayout();
    const endBoundary = this._segmentEndBoundary(previous);
    this._anchor = { viewId: previous.id, start: endBoundary, end: endBoundary };
    this._renderViews();

    const prevView = previous.view;
    if (prevView) {
      if (prevView.raw && typeof prevView.raw.focus === 'function') prevView.raw.focus();
      prevView.el.select(previous.text.length, previous.text.length);
      prevView.selection = { start: previous.text.length, end: previous.text.length };
      this._activeId = previous.id;
    }

    this._afterMutation();
  }

  /** Delete at the right edge of a fragment: remove the next fragment's first token and hand caret over */
  private _boundaryDelete (currentView: GroupView, next: SegmentRuntime): void {
    const targetSlot = next.slots.find(s => s.char.length > 0);
    if (targetSlot && targetSlot.block && typeof targetSlot.block.remove === 'function') {
      targetSlot.block.remove(0, 1);
      if (typeof this.masked.doCommit === 'function') this.masked.doCommit();
    }

    this._rebuildLayout();
    const startBoundary = this._segmentStartBoundary(next);
    this._anchor = { viewId: next.id, start: startBoundary, end: startBoundary };
    this._renderViews();

    const nextView = next.view;
    if (nextView) {
      if (nextView.raw && typeof nextView.raw.focus === 'function') nextView.raw.focus();
      nextView.el.select(0, 0);
      nextView.selection = { start: 0, end: 0 };
      this._activeId = next.id;
    }

    this._afterMutation();
  }

  private _onUndo (e?: Event): void {
    e?.preventDefault?.();
    this.undo();
  }

  private _onRedo (e?: Event): void {
    e?.preventDefault?.();
    this.redo();
  }
}


/** Factory shorthand mirroring {@link InputMask} usage */
export
function createInputMaskGroup<Opts extends FactoryArg = Record<string, unknown>> (
  opts: InputMaskGroupOptions<Opts>,
): InputMaskGroup<Opts> {
  return new InputMaskGroup<Opts>(opts);
}


IMask.InputMaskGroup = InputMaskGroup as any;
(IMask as any).createInputMaskGroup = createInputMaskGroup;
