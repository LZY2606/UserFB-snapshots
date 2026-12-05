// core.js — framework-agnostic editing state machine for the hex trainer.
//
// This module is the single source of truth for the nibble transaction rules:
//   * the first hex digit only creates a display-only half-nibble preview;
//   * the second hex digit produces exactly one committed byte action;
//   * moving the caret, switching view/pane or switching mode cancels the
//     unfinished nibble (no implicit zero fill);
//   * overwrite at EOF with a complete byte appends;
//   * range delete collapses the caret to the deletion start;
//   * undo restores the bytes and the pre-operation selection.
//
// It has no DOM or fetch dependencies, so the same code runs in the browser
// (app.js) and in the Node check suite (test/checks.mjs).

export const ROW_WIDTH = 16;
export const MAX_FILE_SIZE = 16 * 1024 * 1024;
export const HEX_DIGITS = '0123456789ABCDEF';

export function clamp(n, lo, hi) {
  if (n < lo) return lo;
  if (n > hi) return hi;
  return n;
}

export function hexNibble(d) {
  return HEX_DIGITS[clamp(d, 0, 15)];
}

export function hex2(b) {
  return HEX_DIGITS[(b >> 4) & 0x0f] + HEX_DIGITS[b & 0x0f];
}

// Non-printable bytes (including NUL 0x00 and DEL 0x7F) are shown as a dot.
// The dot is still a real per-byte cell carrying its offset, so clicking it
// locates the original byte.
export function isPrintableByte(b) {
  return b >= 0x20 && b <= 0x7e;
}

export function asciiGlyph(b) {
  return isPrintableByte(b) ? String.fromCharCode(b) : '.';
}

// Parse a user-typed offset: hex with optional 0x prefix, or plain decimal
// when the string is all digits and no hex letters are present? The jump box
// speaks hex (the editor's native coordinate); accept "0x" prefix and bare hex.
export function parseOffset(text, size) {
  if (typeof text !== 'string') return null;
  let s = text.trim().replace(/^0[xX]/, '');
  if (s === '') return null;
  if (!/^[0-9a-fA-F]+$/.test(s)) return null;
  const n = parseInt(s, 16);
  if (!Number.isSafeInteger(n) || n < 0 || n > size) return null;
  return n;
}

export function formatOffset(n) {
  return n.toString(16).toUpperCase().padStart(8, '0');
}

export function formatBytes(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MiB`;
}

export function hexKeyToDigit(key) {
  if (typeof key !== 'string' || key.length !== 1) return null;
  const d = HEX_DIGITS.indexOf(key.toUpperCase());
  return d >= 0 ? d : null;
}

export class EditorState {
  constructor(size = 0) {
    this.size = size;
    this.mode = 'overwrite'; // 'overwrite' | 'insert'
    // Selection endpoints. anchor is where a drag/shift selection started;
    // focus is the active caret end. The half-open range is derived sorted.
    this.anchor = 0;
    this.focus = 0;
    // Unfinished nibble preview: { offset, high } or null. Never persisted.
    this.pending = null;
    this.undoDepth = 0;
  }

  selection() {
    return { start: Math.min(this.anchor, this.focus), end: Math.max(this.anchor, this.focus) };
  }

  caret() {
    return this.focus;
  }

  setSize(n) {
    this.size = Math.max(0, n | 0);
    this.anchor = clamp(this.anchor, 0, this.size);
    this.focus = clamp(this.focus, 0, this.size);
    if (this.pending && this.pending.offset > this.size) this.pending = null;
  }

  // Switching mode cancels an unfinished nibble (spec requirement).
  setMode(mode) {
    if (mode !== 'overwrite' && mode !== 'insert') return;
    this.mode = mode;
    this.cancelPending();
  }

  cancelPending() {
    const p = this.pending;
    this.pending = null;
    return p;
  }

  // Restore an exact selection coming from a server operation record
  // (delete collapse / undo snapshot).
  restoreSelection(sel) {
    if (!sel) return;
    this.anchor = clamp(sel.start | 0, 0, this.size);
    this.focus = clamp(sel.end | 0, 0, this.size);
  }

  // Plain click / pointer-down at byte offset o. Shift extends from anchor.
  pointerDown(o, shiftKey = false) {
    this.cancelPending();
    o = clamp(o | 0, 0, this.size);
    if (shiftKey) {
      this.focus = o;
    } else {
      this.anchor = o;
      this.focus = o;
    }
    return this.selection();
  }

  // Drag extension while the pointer is down.
  pointerDrag(o) {
    o = clamp(o | 0, 0, this.size);
    this.focus = o;
    return this.selection();
  }

  // Keyboard caret movement. Arrow keys cancel any pending nibble.
  moveBy(delta, shiftKey = false) {
    this.cancelPending();
    const n = clamp(this.focus + delta, 0, this.size);
    if (shiftKey) {
      this.focus = n;
    } else {
      this.anchor = n;
      this.focus = n;
    }
    return this.selection();
  }

  moveTo(o, shiftKey = false) {
    this.cancelPending();
    o = clamp(o | 0, 0, this.size);
    if (shiftKey) {
      this.focus = o;
    } else {
      this.anchor = o;
      this.focus = o;
    }
    return this.selection();
  }

  // True when a complete byte commit at offset appends/grows the file:
  // insert mode always grows; overwrite at EOF appends per the spec.
  _growsAt(offset) {
    return this.mode === 'insert' || offset >= this.size;
  }

  // Advance the local caret optimistically after a complete byte is produced.
  _advanceAfterCommit(offset) {
    const grows = this._growsAt(offset);
    if (grows) this.size += 1;
    const next = clamp(offset + 1, 0, this.size);
    this.anchor = next;
    this.focus = next;
    return { size: this.size, selection: { start: next, end: next }, grew: grows };
  }

  // Feed one hex digit (0..15). Returns a preview descriptor for the first
  // digit or a complete commit action for the second.
  pressHexDigit(d) {
    d = d & 0x0f;
    if (this.pending && this.pending.offset === this.focus) {
      const offset = this.pending.offset;
      const value = ((this.pending.high & 0x0f) << 4) | d;
      const selBefore = this.selection();
      this.pending = null;
      const optimistic = this._advanceAfterCommit(offset);
      return {
        type: 'commit-byte',
        source: 'hex-nibbles',
        offset,
        value,
        mode: this.mode,
        selBefore,
        grew: optimistic.grew,
        optimistic,
      };
    }
    // No usable pending nibble: the first digit is preview only.
    this.pending = { offset: this.focus, high: d };
    return { type: 'preview', pending: { ...this.pending } };
  }

  // Feed one printable ASCII key in the ASCII pane: one keystroke is one
  // complete byte (no nibble dance). Any pending hex preview is discarded.
  pressPrintableChar(ch) {
    const code = ch.charCodeAt(0);
    if (code < 0x20 || code > 0x7e) return null;
    this.cancelPending();
    const offset = this.focus;
    const selBefore = this.selection();
    const optimistic = this._advanceAfterCommit(offset);
    return {
      type: 'commit-byte',
      source: 'ascii-char',
      offset,
      value: code,
      mode: this.mode,
      selBefore,
      grew: optimistic.grew,
      optimistic,
    };
  }

  // Build the range-delete action for the current non-collapsed selection.
  planDelete() {
    const sel = this.selection();
    if (sel.start === sel.end) return null;
    return { type: 'delete', start: sel.start, end: sel.end, selBefore: sel };
  }

  // Reconcile state with a successful server mutation response.
  applyMutationResponse(res) {
    if (!res) return;
    if (Number.isInteger(res.size)) this.setSize(res.size);
    if (res.op && res.op.selAfter) this.restoreSelection(res.op.selAfter);
    if (Number.isInteger(res.undoDepth)) this.undoDepth = res.undoDepth;
  }

  // Reconcile with an undo response: bytes return and the pre-op selection
  // (op.selBefore) is restored exactly.
  applyUndoResponse(res) {
    if (!res) return;
    if (Number.isInteger(res.size)) this.setSize(res.size);
    if (res.op && res.op.selBefore) this.restoreSelection(res.op.selBefore);
    this.undoDepth = Math.max(0, this.undoDepth - 1);
  }
}

// Rendering helper: describe the two nibble slots of a cell, including the
// transient preview. `byte` is the committed byte from the row cache (or null
// for a not-yet-loaded row).
export function nibbleView(offset, byte, state) {
  const committedHi = byte == null ? null : (byte >> 4) & 0x0f;
  const committedLo = byte == null ? null : byte & 0x0f;
  const pendingHere = state.pending && state.pending.offset === offset ? state.pending : null;
  if (pendingHere) {
    return {
      hi: hexNibble(pendingHere.high),
      lo: committedLo == null ? '?' : hexNibble(committedLo),
      previewSlot: 'hi',
      caretSlot: 'lo',
    };
  }
  return {
    hi: committedHi == null ? '' : hexNibble(committedHi),
    lo: committedLo == null ? '' : hexNibble(committedLo),
    previewSlot: null,
    caretSlot: null,
  };
}
