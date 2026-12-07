// Editable style updates.
//
// A document compiled with `compile(text, { editableStyles: true })` carries,
// on every fragment, a JSON-safe `origin` describing how its fs / PrimaryColour
// / alpha values are derived from the styles and from the tag stream. Dialogues
// carry `marginOrigin` recording which margin sides were explicit in the event
// line (non-zero) versus inherited from the style (raw value 0).
//
// `updateStyles` never mutates its input: it clones the document, folds the
// patch into the style objects, reconciles any direct edits the caller made to
// the compiled structure against the last projected values, and recomputes all
// effective values from the saved dependency operations plus the new styles.

const MARGIN_SIDES = ['left', 'right', 'vertical'];

const MARGIN_STYLE_KEY = {
  left: 'MarginL',
  right: 'MarginR',
  vertical: 'MarginV',
};

const PATCH_FIELDS = new Set([
  'Fontsize',
  'PrimaryColour',
  'MarginL',
  'MarginR',
  'MarginV',
]);

// &HAABBGGRR or &HAABBGGRR&, exactly eight hex digits after &H.
const COLOR_PATCH_RE = /^&[Hh]([0-9a-fA-F]{8})&?$/;
const HEX6_RE = /^[0-9a-fA-F]{6}$/;
const HEX2_RE = /^[0-9a-fA-F]{2}$/;

// Same relative font-size rule as the compiler: \fs+2 multiplies the current
// base by 1 + 2/10 = 1.2, \fs-2 by 0.8. The `> -10` guard is kept identical
// to src/compiler/tag.js.
function relativeFontFactor(delta) {
  return delta > -10 ? 1 + delta / 10 : 1;
}

function isFiniteNumber(value) {
  return typeof value === 'number' && Number.isFinite(value);
}

export function isEditableDocument(doc) {
  return !!doc
    && typeof doc === 'object'
    && doc.editableStyles === true
    && !!doc.styles
    && Array.isArray(doc.dialogues);
}

function validateChanges(doc, changes) {
  if (changes === null || typeof changes !== 'object' || Array.isArray(changes)) {
    throw new TypeError('updateStyles: changes must be a plain object keyed by style name');
  }
  for (const name of Object.keys(changes)) {
    if (!Object.prototype.hasOwnProperty.call(doc.styles, name)) {
      throw new Error(`updateStyles: unknown style "${name}"`);
    }
    const patch = changes[name];
    if (patch === null || typeof patch !== 'object' || Array.isArray(patch)) {
      throw new Error(`updateStyles: patch for style "${name}" must be an object`);
    }
    for (const field of Object.keys(patch)) {
      if (!PATCH_FIELDS.has(field)) {
        throw new Error(`updateStyles: unsupported field "${field}" on style "${name}"`);
      }
      const value = patch[field];
      if (field === 'Fontsize') {
        if (!isFiniteNumber(value) || value <= 0) {
          throw new Error(`updateStyles: Fontsize for style "${name}" must be a positive finite number`);
        }
      } else if (field === 'PrimaryColour') {
        if (typeof value !== 'string' || !COLOR_PATCH_RE.test(value)) {
          throw new Error(`updateStyles: PrimaryColour for style "${name}" must look like &HAABBGGRR or &HAABBGGRR&`);
        }
      } else if (
        !isFiniteNumber(value)
        || !Number.isInteger(value)
        || value < 0
      ) {
        throw new Error(`updateStyles: ${field} for style "${name}" must be a non-negative integer`);
      }
    }
  }
}

function applyStylePatch(styles, changes) {
  for (const [name, patch] of Object.entries(changes)) {
    const entry = styles[name];
    if (patch.Fontsize !== undefined) {
      entry.style.Fontsize = patch.Fontsize;
      entry.tag.fs = patch.Fontsize;
    }
    if (patch.PrimaryColour !== undefined) {
      const match = patch.PrimaryColour.match(COLOR_PATCH_RE);
      const alpha = match[1].slice(0, 2).toUpperCase();
      const colour = match[1].slice(2, 8).toUpperCase();
      entry.tag.a1 = alpha;
      entry.tag.c1 = colour;
      entry.style.PrimaryColour = `&H${alpha}${colour}`;
    }
    if (patch.MarginL !== undefined) {
      entry.style.MarginL = patch.MarginL;
    }
    if (patch.MarginR !== undefined) {
      entry.style.MarginR = patch.MarginR;
    }
    if (patch.MarginV !== undefined) {
      entry.style.MarginV = patch.MarginV;
    }
  }
}

function normalizeHex(value, length) {
  if (typeof value !== 'string') return null;
  const trimmed = value.trim();
  const withHash = trimmed.match(/^&[Hh]?([0-9a-fA-F]+)&?$/);
  const candidate = withHash ? withHash[1] : trimmed;
  if (length === 6 && HEX6_RE.test(candidate)) return candidate.toUpperCase();
  if (length === 2 && HEX2_RE.test(candidate)) return candidate.toUpperCase();
  return null;
}

// Create an origin for a fragment that has none (e.g. a fragment the caller
// added by hand). Its existing compiled tag fields are absolute overrides;
// missing fields stay inherited.
function ensureFragmentOrigin(fragment) {
  if (fragment.origin && fragment.origin.v === 1 && Array.isArray(fragment.origin.fs)) {
    return fragment.origin;
  }
  const tag = fragment.tag || {};
  const origin = {
    v: 1,
    fs: [],
    c1: [],
    a1: [],
    last: {
      fs: tag.fs,
      c1: tag.c1,
      a1: tag.a1,
    },
  };
  if (isFiniteNumber(tag.fs)) {
    origin.fs = [{ t: 'abs', v: tag.fs }];
  } else if (typeof tag.fs === 'string' && tag.fs.trim() !== '' && Number.isFinite(Number(tag.fs))) {
    origin.fs = [{ t: 'abs', v: Number(tag.fs) }];
  }
  const c1 = normalizeHex(tag.c1, 6);
  if (c1) origin.c1 = [{ t: 'abs', v: c1 }];
  const a1 = normalizeHex(tag.a1, 2);
  if (a1) origin.a1 = [{ t: 'abs', v: a1 }];
  fragment.origin = origin;
  return origin;
}

// Fold direct edits to the compiled structure back into the saved dependency
// relations. This runs on the cloned document only.
function reconcileFragment(fragment) {
  if (!fragment.tag || typeof fragment.tag !== 'object') {
    fragment.tag = {};
  }
  const origin = ensureFragmentOrigin(fragment);
  const tag = fragment.tag;

  // Font size: a changed tag.fs is a new absolute override; removing the field
  // cancels the override and any relative dependency so the value is inherited
  // again from the slice's current chain.
  if (tag.fs === undefined) {
    origin.fs = [];
  } else if (tag.fs !== origin.last.fs) {
    const value = isFiniteNumber(tag.fs) ? tag.fs : Number(tag.fs);
    if (!Number.isFinite(value)) {
      throw new Error('updateStyles: fragment.tag.fs must be a finite number');
    }
    origin.fs = [{ t: 'abs', v: value }];
  }

  if (tag.c1 === undefined) {
    origin.c1 = [];
  } else if (tag.c1 !== origin.last.c1) {
    const colour = normalizeHex(tag.c1, 6);
    if (!colour) {
      throw new Error('updateStyles: fragment.tag.c1 must be a 6-digit BBGGRR hex string');
    }
    origin.c1 = [{ t: 'abs', v: colour }];
  }

  if (tag.a1 === undefined) {
    origin.a1 = [];
  } else if (tag.a1 !== origin.last.a1) {
    const alpha = normalizeHex(tag.a1, 2);
    if (!alpha) {
      throw new Error('updateStyles: fragment.tag.a1 must be a 2-digit AA hex string');
    }
    origin.a1 = [{ t: 'abs', v: alpha }];
  }
}

function reconcileMargins(doc, dialogue) {
  if (!dialogue.margin || typeof dialogue.margin !== 'object') {
    dialogue.margin = { left: 0, right: 0, vertical: 0 };
  }
  if (!dialogue.marginOrigin || typeof dialogue.marginOrigin !== 'object') {
    dialogue.marginOrigin = {};
  }
  for (const side of MARGIN_SIDES) {
    let origin = dialogue.marginOrigin[side];
    if (!origin || typeof origin !== 'object') {
      origin = { raw: 0, last: dialogue.margin[side] ?? 0 };
      dialogue.marginOrigin[side] = origin;
    }
    const current = dialogue.margin[side];
    if (current === undefined || current === null || current === 0) {
      // Assigning 0 or deleting the side means "inherit from the style".
      origin.raw = 0;
    } else if (isFiniteNumber(current) && Number.isInteger(current) && current >= 0) {
      if (current !== origin.last) {
        // A direct change to a non-zero margin is a new explicit value.
        origin.raw = current;
      }
    } else {
      throw new Error(`updateStyles: dialogue.margin.${side} must be a non-negative integer or 0`);
    }
  }
}

function reconcileDocument(doc) {
  for (const dialogue of doc.dialogues) {
    if (!doc.styles[dialogue.style]) {
      throw new Error(`updateStyles: dialogue references unknown style "${dialogue.style}"`);
    }
    reconcileMargins(doc, dialogue);
    for (const slice of dialogue.slices) {
      if (!doc.styles[slice.style]) {
        throw new Error(`updateStyles: slice references unknown style "${slice.style}"`);
      }
      for (const fragment of slice.fragments) {
        reconcileFragment(fragment);
      }
    }
  }
}

// Recompute every projected value from the saved operation lists and the
// current styles. The per-slice cursors are rebuilt in fragment order, so
// repeated updates never multiply on top of a previously projected number.
export function projectEditableDocument(doc) {
  for (const dialogue of doc.dialogues) {
    const dialogueStyle = doc.styles[dialogue.style];
    if (!dialogueStyle) {
      throw new Error(`updateStyles: dialogue references unknown style "${dialogue.style}"`);
    }

    if (dialogue.marginOrigin) {
      for (const side of MARGIN_SIDES) {
        const origin = dialogue.marginOrigin[side];
        if (!origin) continue;
        const styleMargin = dialogueStyle.style[MARGIN_STYLE_KEY[side]];
        const resolved = origin.raw !== 0 ? origin.raw : styleMargin;
        if (!dialogue.margin || typeof dialogue.margin !== 'object') {
          dialogue.margin = { left: 0, right: 0, vertical: 0 };
        }
        dialogue.margin[side] = resolved;
        origin.last = resolved;
      }
    }

    for (const slice of dialogue.slices) {
      const styleEntry = doc.styles[slice.style];
      if (!styleEntry) {
        throw new Error(`updateStyles: slice references unknown style "${slice.style}"`);
      }
      const styleTag = styleEntry.tag;
      let fontSize = styleTag.fs;
      let colourSource = { kind: 'style' };
      let alphaSource = { kind: 'style' };

      for (const fragment of slice.fragments) {
        if (!fragment.origin) {
          // Without a source there is no dependency to project; make sure the
          // compiled tag object stays usable.
          if (!fragment.tag || typeof fragment.tag !== 'object') {
            fragment.tag = {};
          }
          continue;
        }
        const origin = fragment.origin;
        if (!fragment.tag || typeof fragment.tag !== 'object') {
          fragment.tag = {};
        }

        for (const op of origin.fs || []) {
          if (op.t === 'abs') {
            fontSize = op.v;
          } else if (op.t === 'rel') {
            fontSize = relativeFontFactor(op.d) * fontSize;
          }
        }
        fragment.tag.fs = fontSize;
        origin.last.fs = fontSize;

        for (const op of origin.c1 || []) {
          if (op.t === 'abs') {
            colourSource = { kind: 'abs', v: op.v };
          } else if (op.t === 'reset') {
            colourSource = { kind: 'style' };
          }
        }
        const colour = colourSource.kind === 'abs' ? colourSource.v : styleTag.c1;
        fragment.tag.c1 = colour;
        origin.last.c1 = colour;

        for (const op of origin.a1 || []) {
          if (op.t === 'abs') {
            alphaSource = { kind: 'abs', v: op.v };
          }
        }
        const alpha = alphaSource.kind === 'abs' ? alphaSource.v : styleTag.a1;
        fragment.tag.a1 = alpha;
        origin.last.a1 = alpha;
      }
    }
  }
  return doc;
}

export function updateStyles(document, changes) {
  if (!isEditableDocument(document)) {
    throw new Error('updateStyles: document has no editable style sources; compile it with compile(text, { editableStyles: true })');
  }
  validateChanges(document, changes);
  // Full deep copy: the returned document shares no mutable object with the
  // input, and the input (and `changes`) are never written.
  const next = structuredClone(document);
  applyStylePatch(next.styles, changes);
  reconcileDocument(next);
  projectEditableDocument(next);
  return next;
}

// Serialize the tracked dependency operations back into ASS tag inner text
// (without leading backslashes). The decompiler wraps these in braces.
export function serializeOriginTags(origin) {
  const inner = [];
  if (origin) {
    for (const op of origin.fs || []) {
      if (op.t === 'abs') {
        inner.push(`fs${op.v}`);
      } else if (op.t === 'rel') {
        inner.push(`fs${op.d > 0 ? '+' : ''}${op.d}`);
      }
    }
    for (const op of origin.c1 || []) {
      if (op.t === 'abs') {
        inner.push(`1c&H${op.v}&`);
      } else if (op.t === 'reset') {
        // Empty colour reset: \c (or \1c) drops the RGB override and the
        // fragment depends on the current slice style's PrimaryColour again.
        inner.push('c');
      }
    }
    for (const op of origin.a1 || []) {
      if (op.t === 'abs') {
        inner.push(`1a&H${op.v}&`);
      }
    }
  }
  return inner;
}

// Event-line margin fields for editable documents: an explicit side keeps its
// raw non-zero value even when it equals the style margin; an inherited side is
// written as 0 so ASS itself resolves it from the style.
export function editableMarginValues(dialogue) {
  const origin = dialogue.marginOrigin || {};
  return MARGIN_SIDES.map((side) => {
    const item = origin[side];
    return item && item.raw !== 0 ? String(item.raw) : '0';
  });
}
