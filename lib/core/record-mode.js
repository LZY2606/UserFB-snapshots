/*
 * Record group mode ("groupMode: "record"")
 *
 * The default mask engine treats a quantified parenthesized group such as
 * `(99-99;){1,3}` as one flat, shiftable buffer: deleting a character replays
 * every later valid character through the whole mask, so characters of one
 * repetition are pulled into the next one.
 *
 * In record mode every repetition is an independent record. The lexer still
 * parses the ordinary mask grammar (the supported shape is analysed with the
 * quantifier fixed to its upper bound, so the position engine owns all fixed
 * slots of every record), but all edits are confined to the record that owns
 * the targeted position. This module only adds the record geometry, the
 * per-record snapshots and the record-local edit plans; the characters are
 * still validated with the lexer-generated position tests and written through
 * the shared `writeBuffer` chain.
 */

import { cloneTestEntry } from "./clone.js";
import { keys } from "./keycode.js";
import { caret } from "./positioning.js";
import { getTest, seekNext } from "./rule-engine.js";

export const RECORD_GROUP_MODE = "record";

// The supported surface: exactly one parenthesized group followed by a finite
// integer quantifier (`{n}` or `{min,max}`). The group body is inspected on the
// parsed token tree as well, which rejects nested optional blocks (`[ ]`),
// branches (`|`), nested groups and inner quantifiers.
const RECORD_MASK_SHAPE = /^\(([\s\S]*)\)\{(\d+)(?:,(\d+))?\}$/;

function recordUnsupported(mask, reason) {
  return new Error(
    'Inputmask: groupMode:"record" only supports a fixed-width parenthesized ' +
      'group with a finite quantifier, e.g. mask:"(99-99;){1,3}". ' +
      reason +
      ". Received mask: " +
      JSON.stringify(mask)
  );
}

/**
 * Validate the outer mask shape and derive the mask handed to the lexer.
 *
 * The analysis mask fixes the quantifier to the upper bound (`(BODY){max}`),
 * so the position engine always resolves every record's slots and the display
 * template keeps all fixed groups. The original lower bound is retained for
 * the record completeness rule (at least `min` non-empty records).
 *
 * @param {string} mask
 * @returns {{rawMask:string, body:string, min:number, max:number, analysisMask:string}}
 */
export function parseRecordMask(mask) {
  if (typeof mask !== "string") {
    throw recordUnsupported(mask, "the mask must be a string");
  }
  const match = RECORD_MASK_SHAPE.exec(mask);
  if (!match) {
    throw recordUnsupported(
      mask,
      "expected a single parenthesized group followed by a finite quantifier"
    );
  }
  const body = match[1];
  let min;
  let max;
  if (match[3] === undefined) {
    min = max = parseInt(match[2], 10);
  } else {
    min = parseInt(match[2], 10);
    max = parseInt(match[3], 10);
  }
  if (
    !Number.isFinite(min) ||
    !Number.isFinite(max) ||
    min < 1 ||
    max < min
  ) {
    throw recordUnsupported(
      mask,
      "quantifier bounds must be finite positive integers with min <= max"
    );
  }
  return {
    rawMask: mask,
    body,
    min,
    max,
    analysisMask: "(" + body + "){" + max + "}"
  };
}

/**
 * Build the immutable record geometry from the lexer token tree of the
 * fixed-upper-bound analysis mask.
 *
 * @param {object} spec result of {@link parseRecordMask}
 * @param {import("./masktoken.js").MaskToken[]} maskToken
 * @returns {object} recordModel attached to the maskset
 */
export function createRecordModel(spec, maskToken) {
  const root = Array.isArray(maskToken) ? maskToken[0] : maskToken;
  const topMatches = (root && root.matches) || [];
  const groupToken = topMatches.find((token) => token && token.isGroup === true);
  const quantToken = topMatches.find(
    (token) => token && token.isQuantifier === true
  );
  if (!groupToken || !quantToken) {
    throw recordUnsupported(
      spec.rawMask,
      "the lexer did not produce one group followed by its quantifier"
    );
  }
  const quantifier = quantToken.quantifier || {};
  if (quantifier.min !== spec.max || quantifier.max !== spec.max) {
    throw recordUnsupported(
      spec.rawMask,
      "the quantifier could not be resolved to the fixed upper bound"
    );
  }

  const atoms = groupToken.matches || [];
  for (const atom of atoms) {
    if (!atom || typeof atom !== "object") continue;
    if (Array.isArray(atom.matches) || atom.isGroup || atom.isOptional ||
      atom.isAlternator || atom.isQuantifier) {
      throw recordUnsupported(
        spec.rawMask,
        "the group body must contain only character definitions and literal " +
          "separators; nested optional blocks, branches, nested groups and " +
          "other quantifiers are not supported"
      );
    }
  }

  const groupLength = atoms.length;
  const slotDescriptors = [];
  const literalDescriptors = [];
  atoms.forEach((atom, offset) => {
    if (atom.static === true) {
      literalDescriptors.push({ offset, char: atom.def });
    } else {
      slotDescriptors.push({ offset, atom });
    }
  });
  if (slotDescriptors.length === 0) {
    throw recordUnsupported(
      spec.rawMask,
      "the group must contain at least one character definition"
    );
  }

  const length = spec.max * groupLength;
  const posToGroup = new Array(length);
  const groups = [];
  const editablePositions = [];
  for (let index = 0; index < spec.max; index++) {
    const start = index * groupLength;
    const slots = slotDescriptors.map(({ offset, atom }) => ({
      pos: start + offset,
      offset,
      atom
    }));
    const literals = literalDescriptors.map(({ offset, char }) => ({
      pos: start + offset,
      char
    }));
    groups.push({
      index,
      start,
      end: start + groupLength - 1,
      groupLength,
      slots,
      editable: slots.map((slot) => slot.pos),
      literals
    });
    editablePositions.push(...slots.map((slot) => slot.pos));
    for (let pos = start; pos < start + groupLength; pos++) {
      posToGroup[pos] = index;
    }
  }

  return {
    kind: RECORD_GROUP_MODE,
    min: spec.min,
    max: spec.max,
    groupLength,
    length,
    atoms,
    groups,
    posToGroup,
    editablePositions
  };
}

/**
 * @param {import("./inputmask.js").default} inputmask
 * @returns {object | undefined}
 */
function modelOf(inputmask) {
  return inputmask && inputmask.maskset && inputmask.maskset.recordModel;
}

function normalizeSelection(pos) {
  if (!pos) return { begin: 0, end: 0 };
  let begin = typeof pos.begin === "number" ? pos.begin : 0;
  let end = typeof pos.end === "number" ? pos.end : begin;
  if (end < begin) {
    const tmp = begin;
    begin = end;
    end = tmp;
  }
  return { begin, end };
}

function groupAtPos(model, pos) {
  if (pos <= 0) return model.groups[0];
  if (pos >= model.length) return model.groups[model.groups.length - 1];
  const index = model.posToGroup[pos];
  return model.groups[index === undefined ? Math.min(model.max - 1, Math.floor(pos / model.groupLength)) : index];
}

/**
 * Nearest editable display position at or to the right of `pos`, skipping
 * literal separators.
 */
function nearestEditableRight(model, pos) {
  for (const editablePos of model.editablePositions) {
    if (editablePos >= pos) return editablePos;
  }
  return model.editablePositions[model.editablePositions.length - 1];
}

/**
 * Nearest editable display position strictly to the left of `pos`, skipping
 * literal separators.
 */
function nearestEditableLeft(model, pos) {
  let found = null;
  for (const editablePos of model.editablePositions) {
    if (editablePos < pos) found = editablePos;
    else break;
  }
  return found;
}

function slotIsFilled(inputmask, slot) {
  const entry = inputmask.maskset.validPositions[slot.pos];
  if (!entry || !entry.match || entry.match.static === true) return false;
  if (entry.input === undefined || entry.input === null) return false;
  if (entry.generatedInput === true) return false;
  // A generated placeholder fill carries the slot placeholder (`_` by default)
  // rather than a real character.
  if (slot.atom && entry.input === slot.atom.placeholder) return false;
  return true;
}

/**
 * Read the packed editable characters of one record in slot order.
 * @returns {string[]}
 */
function readGroupChars(inputmask, group) {
  const chars = [];
  for (const slot of group.slots) {
    if (slotIsFilled(inputmask, slot)) {
      chars.push(inputmask.maskset.validPositions[slot.pos].input);
    }
  }
  return chars;
}

/**
 * Seat a packed character sequence at the record's leftmost editable slots and
 * publish proper valid-position entries built through the position engine.
 */
function writeGroupChars(inputmask, group, chars) {
  const maskset = inputmask.maskset;
  for (const slot of group.slots) {
    delete maskset.validPositions[slot.pos];
  }
  chars.forEach((char, index) => {
    const pos = group.slots[index].pos;
    const testEntry = getTest.call(inputmask, pos);
    maskset.validPositions[pos] = cloneTestEntry({ ...testEntry, input: char });
  });
}

function arraysEqual(a, b) {
  return a.length === b.length && a.every((value, index) => value === b[index]);
}

function charMatchesSlot(inputmask, slot, char) {
  const test = getTest.call(inputmask, slot.pos).match;
  if (test.fn != null) {
    try {
      return test.fn.test(
        char,
        inputmask.maskset,
        slot.pos,
        false,
        inputmask.opts,
        false
      ) !== false;
    } catch (e) {
      return false;
    }
  }
  return char === test.def || char === inputmask.opts.skipOptionalPartCharacter;
}

/**
 * Independent snapshot of every fixed record slot. Each call returns fresh
 * objects/arrays; the optional synchronous `groupValidator` is only invoked
 * for completely filled records.
 *
 * @returns {Array<{index:number, unmaskedValue:string, state:"empty"|"partial"|"valid"|"invalid"}>}
 */
export function getRecordGroups(inputmask) {
  const model = modelOf(inputmask);
  if (!model) return undefined;
  const validator =
    typeof inputmask.opts.groupValidator === "function"
      ? inputmask.opts.groupValidator
      : null;
  return model.groups.map((group) => {
    const chars = readGroupChars(inputmask, group);
    const unmaskedValue = chars.join("");
    let state;
    if (unmaskedValue === "") {
      state = "empty";
    } else if (chars.length < group.slots.length) {
      state = "partial";
    } else if (validator) {
      state =
        validator.call(inputmask.opts, {
          index: group.index,
          unmaskedValue
        }) === true
          ? "valid"
          : "invalid";
    } else {
      state = "valid";
    }
    return { index: group.index, unmaskedValue, state };
  });
}

/**
 * Record-aware completeness: at least the quantifier minimum of records must
 * be non-empty and every non-empty record must be `valid` (a partial or
 * semantically invalid record blocks completion). Empty records in between do
 * not affect later records.
 */
export function recordIsComplete(inputmask) {
  const model = modelOf(inputmask);
  if (!model) {
    // Defensive: fall back to the engine answer when no model is attached.
    return false;
  }
  const groups = getRecordGroups(inputmask);
  const nonEmpty = groups.filter((group) => group.state !== "empty");
  if (nonEmpty.length < model.min) return false;
  return groups.every(
    (group) => group.state === "empty" || group.state === "valid"
  );
}

/**
 * Plan and commit a Backspace/Delete edit confined to records.
 *
 * Collapsed caret: Delete targets the nearest editable position to the right
 * and Backspace the nearest to the left (literal separators are skipped); the
 * targeted record removes that character and collapses left inside itself.
 * A non-collapsed selection clears the selected editable characters in every
 * intersecting record and collapses each of those records to its own left.
 *
 * @returns {{changed:boolean, caret:number}}
 */
export function recordRemove(inputmask, pos, key) {
  const model = modelOf(inputmask);
  const selection = normalizeSelection(pos);

  if (selection.begin !== selection.end) {
    const begin = selection.begin;
    const end = selection.end;
    let changed = false;
    for (const group of model.groups) {
      const before = readGroupChars(inputmask, group);
      const remaining = [];
      for (const slot of group.slots) {
        const filled = slotIsFilled(inputmask, slot);
        const selected = slot.pos >= begin && slot.pos < end;
        if (filled && selected) {
          changed = true; // a selected editable character is removed
        } else if (filled) {
          remaining.push(inputmask.maskset.validPositions[slot.pos].input);
        }
      }
      // Collapse this record to its own left only when the selection touched it.
      if (!arraysEqual(remaining, before)) {
        writeGroupChars(inputmask, group, remaining);
      }
    }
    // Caret collapses to the selection start, which stays inside the start record.
    return { changed, caret: begin };
  }

  const targetPos =
    key === keys.Delete
      ? nearestEditableRight(model, selection.begin)
      : nearestEditableLeft(model, selection.begin);
  if (targetPos === null || targetPos === undefined) {
    return { changed: false, caret: selection.begin };
  }
  const group = groupAtPos(model, targetPos);
  const slotIndex = group.slots.findIndex((slot) => slot.pos === targetPos);
  const chars = readGroupChars(inputmask, group);
  if (slotIndex < 0 || slotIndex >= chars.length) {
    // Nothing real to delete at the targeted (possibly empty) slot.
    return { changed: false, caret: targetPos };
  }
  const next = chars
    .slice(0, slotIndex)
    .concat(chars.slice(slotIndex + 1));
  writeGroupChars(inputmask, group, next);
  // The caret stays at the editable position where the edit targeted.
  return { changed: true, caret: targetPos };
}

/**
 * Plan and commit a single character insertion (ordinary typing or typing
 * over a selection). The edit never crosses record boundaries: with a
 * collapsed caret the character is inserted into the targeted record's packed
 * sequence; with a selection the selected editable characters of all
 * intersecting records are cleared and collapsed first, then the new character
 * is written into the record owning the selection start.
 *
 * Any overflow (more characters than the record has slots) or an illegal
 * character rejects the whole edit before any state is mutated.
 *
 * @returns {{ok:boolean, caret?:number, seatPos?:number}}
 */
export function recordChar(inputmask, event, char) {
  const model = modelOf(inputmask);
  const input = inputmask.el;
  const pos = caret.call(inputmask, input);
  const selection = normalizeSelection(pos);

  // Draft packed sequences per record; nothing is written until the edit is
  // fully validated.
  const drafts = new Map();
  for (const group of model.groups) {
    drafts.set(group.index, readGroupChars(inputmask, group));
  }

  let startGroup;
  let insertIndex;

  if (selection.begin !== selection.end) {
    const begin = selection.begin;
    const end = selection.end;
    // Clear selected editable characters record by record and collapse each.
    for (const group of model.groups) {
      const remaining = [];
      for (const slot of group.slots) {
        const filled = slotIsFilled(inputmask, slot);
        const selected = slot.pos >= begin && slot.pos < end;
        if (filled && !selected) {
          remaining.push(inputmask.maskset.validPositions[slot.pos].input);
        }
      }
      drafts.set(group.index, remaining);
    }
    startGroup = groupAtPos(model, begin);
    const startSlot = startGroup.slots.find((slot) => slot.pos >= begin) ||
      startGroup.slots[startGroup.slots.length - 1];
    const startSlotIndex = startGroup.slots.indexOf(startSlot);
    insertIndex = Math.min(startSlotIndex, drafts.get(startGroup.index).length);
  } else {
    const targetPos = nearestEditableRight(model, selection.begin);
    startGroup = groupAtPos(model, targetPos);
    const slotIndex = startGroup.slots.findIndex(
      (slot) => slot.pos === targetPos
    );
    insertIndex = Math.max(0, Math.min(slotIndex, drafts.get(startGroup.index).length));
  }

  const currentChars = drafts.get(startGroup.index);
  const candidate = currentChars
    .slice(0, insertIndex)
    .concat(char, currentChars.slice(insertIndex));

  if (candidate.length > startGroup.slots.length) {
    return { ok: false }; // record overflow -> atomic rejection
  }
  const seatSlot = startGroup.slots[insertIndex];
  if (!charMatchesSlot(inputmask, seatSlot, char)) {
    return { ok: false }; // illegal character -> atomic rejection
  }

  // Publish the validated candidate as the draft for the start record so the
  // commit loop writes the insertion (not the pre-insertion sequence).
  drafts.set(startGroup.index, candidate);

  // Commit every record whose draft changed (selection clearing can touch
  // several records).
  for (const group of model.groups) {
    const draft = drafts.get(group.index);
    const current = readGroupChars(inputmask, group);
    if (!arraysEqual(draft, current)) {
      writeGroupChars(inputmask, group, draft);
    }
  }

  const seatedPos = seatSlot.pos;
  // Advance to the next editable position (literals skipped); at the very end
  // seekNext lands just past the final character.
  const nextCaret = seekNext.call(inputmask, seatedPos);
  return { ok: true, caret: nextCaret, seatPos: seatedPos };
}

/**
 * Parse one paste chunk into record characters. Literal separators of the
 * group template may be present or omitted; the chunk must not carry more
 * editable characters than the group has slots and every character must match
 * its position test.
 *
 * @returns {{ok:boolean, chars?:string[]}}
 */
function parsePasteChunk(model, chunk) {
  const atoms = model.atoms;
  let atomIndex = 0;
  const chars = [];
  for (const char of chunk) {
    let literalConsumed = false;
    // Walk literal atoms: a matching literal in the paste is consumed with the
    // character; a non-matching literal means the separator was omitted and is
    // skipped without consuming the paste character.
    while (atomIndex < atoms.length && atoms[atomIndex].static === true) {
      if (atoms[atomIndex].def === char) {
        atomIndex++;
        literalConsumed = true;
        break;
      }
      atomIndex++;
    }
    if (literalConsumed) continue;
    if (atomIndex >= atoms.length) return { ok: false };
    const atom = atoms[atomIndex];
    if (atom.static === true) return { ok: false };
    const test = atom.fn;
    let matches = false;
    if (test != null) {
      try {
        matches = test.test(char, null, atomIndex, false, null, false) !== false;
      } catch (e) {
        matches = false;
      }
    } else {
      matches = char === atom.def;
    }
    if (!matches) return { ok: false };
    chars.push(char);
    atomIndex++;
    if (chars.length > model.groups[0].slots.length) return { ok: false };
  }
  return { ok: true, chars };
}

/**
 * Record-aware paste. Text without `;` writes only the record at the caret.
 * Text containing `;` writes chunks from the current record onwards; each
 * semicolon explicitly advances to the next record. A trailing semicolon is
 * the group's own trailing literal and does not advance past the last chunk.
 * Any chunk overflow, illegal character or exceed of the maximum record count
 * rejects the whole paste atomically.
 *
 * @returns {{ok:boolean, caret?:number}}
 */
export function recordPastePlan(inputmask, text, caretPos) {
  const model = modelOf(inputmask);
  if (typeof text !== "string" || text.length === 0) {
    return { ok: false };
  }
  const caret = normalizeSelection(caretPos);
  const startGroup = groupAtPos(model, caret.begin);

  const chunks = text.split(";");
  if (chunks.length > 1 && chunks[chunks.length - 1] === "") {
    chunks.pop(); // trailing group literal separator
  }
  if (startGroup.index + chunks.length > model.max) {
    return { ok: false }; // more records than the fixed slots allow
  }

  const parsed = [];
  for (const chunk of chunks) {
    const result = parsePasteChunk(model, chunk);
    if (!result.ok) return { ok: false };
    parsed.push(result.chars);
  }
  // Validate every character against the slot it will occupy before mutating.
  for (let i = 0; i < parsed.length; i++) {
    const group = model.groups[startGroup.index + i];
    const chars = parsed[i];
    if (chars.length > group.slots.length) return { ok: false };
    for (let j = 0; j < chars.length; j++) {
      if (!charMatchesSlot(inputmask, group.slots[j], chars[j])) {
        return { ok: false };
      }
    }
  }

  const commits = [];
  for (let i = 0; i < parsed.length; i++) {
    const group = model.groups[startGroup.index + i];
    const chars = parsed[i];
    writeGroupChars(inputmask, group, chars);
    commits.push({ group, chars });
  }

  const last = commits[commits.length - 1];
  let caretPosition;
  if (last.chars.length > 0) {
    caretPosition = seekNext.call(
      inputmask,
      last.group.slots[last.chars.length - 1].pos
    );
  } else {
    caretPosition = last.group.start;
  }
  return { ok: true, caret: caretPosition };
}
