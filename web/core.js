// Course-specific tactile shorthand core (DOM-free).
// Shared verbatim by the browser UI and test/checks.mjs. No translation
// service, no braille-standard conformance claim.
//
// Invariants implemented here:
//  * forward: longest source (grapheme count) -> higher priority -> smaller id
//  * wholeWord only when neither neighbouring grapheme is ASCII A-Z/a-z
//  * unmatched graphemes become explicit unencoded units (1 unit per grapheme)
//  * every unit carries its source grapheme/character range
//  * reverse input is a list of candidates, never an implicit first pick
//  * existing interpretation is kept only if it is still among the candidates
//  * stale unit maps cannot be written back after adjacent text edits

export const SCHEMA = 1;
export const MAX_RULE_CELLS = 3;
export const MAX_REVERSE_CELLS = 64;
const BRAILLE_MIN = 0x2800;
const BRAILLE_MAX = 0x28ff;

export class DomainError extends Error {
  constructor(code, message, details = {}) {
    super(message);
    this.name = 'DomainError';
    this.code = code;
    this.details = details;
  }
}
const fail = (code, message, details) => { throw new DomainError(code, message, details); };

export const staleMappingError = (m = '旧映射已过期，必须按当前原文重新计算') =>
  new DomainError('STALE_MAPPING', m);
export const confirmationRequiredError = (m, details = {}) =>
  new DomainError('CONFIRMATION_REQUIRED', m, details);

const segmenter = new Intl.Segmenter(undefined, { granularity: 'grapheme' });
const segmentCache = new Map();

export function graphemes(text) {
  const key = String(text);
  const hit = segmentCache.get(key);
  if (hit) return hit;
  const out = [];
  for (const part of segmenter.segment(key)) {
    out.push({ index: part.index, segment: part.segment });
  }
  if (segmentCache.size > 4000) segmentCache.clear();
  segmentCache.set(key, out);
  return out;
}
export const graphemeTexts = (text) => graphemes(text).map((g) => g.segment);
export const codePoints = (text) => Array.from(String(text));

export function isAsciiLetter(ch) {
  return typeof ch === 'string' && ch.length === 1 &&
    ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'));
}

export function graphemeIndexOf(text, charOffset) {
  const list = graphemes(text);
  for (let i = 0; i < list.length; i++) {
    if (list[i].index >= charOffset) return i;
  }
  return list.length;
}

export function wordBoundaryAt(text, start, end) {
  const list = graphemes(text);
  const left = graphemeIndexOf(text, start);
  const right = graphemeIndexOf(text, end);
  const before = left > 0 ? list[left - 1].segment : '';
  const after = right < list.length ? list[right].segment : '';
  return (before === '' || !isAsciiLetter(before)) && (after === '' || !isAsciiLetter(after));
}

export function compareMatches(a, b) {
  if (a.graphemes !== b.graphemes) return b.graphemes - a.graphemes;
  if (a.priority !== b.priority) return b.priority - a.priority;
  if (a.id !== b.id) return a.id < b.id ? -1 : 1;
  return a.index - b.index;
}

// ---------------------------- rule validation -----------------------------

export function validateRule(raw, seen) {
  const ids = seen || new Map();
  if (!raw || typeof raw !== 'object' || Array.isArray(raw)) fail('RULE_SHAPE', '规则必须是对象');
  if (typeof raw.id !== 'string' || raw.id.length === 0) fail('RULE_ID', '规则 id 必须是非空字符串');
  if (ids.has(raw.id)) fail('RULE_ID_DUPLICATE', `规则 id 重复: ${raw.id}`);
  if (typeof raw.source !== 'string' || raw.source.length === 0) fail('RULE_SOURCE', `规则 ${raw.id} 的 source 必须非空`);
  if (typeof raw.cells !== 'string') fail('RULE_CELLS', `规则 ${raw.id} 的 cells 必须是字符串`);
  const cps = codePoints(raw.cells);
  if (cps.length < 1 || cps.length > MAX_RULE_CELLS) {
    fail('RULE_CELLS_LENGTH', `规则 ${raw.id} 的 cells 必须是 1 至 ${MAX_RULE_CELLS} 个盲文区码点`);
  }
  for (const cp of cps) {
    const n = cp.codePointAt(0);
    if (n < BRAILLE_MIN || n > BRAILLE_MAX) {
      fail('RULE_CELLS_RANGE', `规则 ${raw.id} 的 cells 含非盲文区码点 U+${n.toString(16).toUpperCase()}`);
    }
  }
  const priority = raw.priority === undefined ? 0 : raw.priority;
  if (!Number.isSafeInteger(priority)) fail('RULE_PRIORITY', `规则 ${raw.id} 的 priority 必须是整数`);
  const wholeWord = raw.wholeWord === undefined ? false : raw.wholeWord;
  if (typeof wholeWord !== 'boolean') fail('RULE_WHOLEWORD', `规则 ${raw.id} 的 wholeWord 必须是布尔值`);
  ids.set(raw.id, true);
  return {
    id: raw.id,
    source: raw.source,
    cells: raw.cells,
    priority,
    wholeWord,
    sourceGraphemes: graphemeTexts(raw.source).length,
    cellsCodePoints: cps.length,
    cellsGraphemes: graphemeTexts(raw.cells).length,
  };
}

export function normalizeRules(rules, options = {}) {
  if (!Array.isArray(rules)) fail('RULES_SHAPE', 'rules 必须是数组');
  const ids = new Map();
  const synthesize = options.synthesizeIds !== false;
  const out = rules.map((rule, index) => {
    let prepared = rule;
    if (synthesize && rule && typeof rule === 'object') {
      // Textbook case files in materials may omit ids. Give missing or blank
      // ids a stable, document-order id so tie-breaking stays deterministic
      // and unique.
      const missing = rule.id === undefined || rule.id === null ||
        (typeof rule.id === 'string' && rule.id.trim() === '');
      if (missing) prepared = { ...rule, id: 'rule-' + String(index).padStart(3, '0') };
    }
    try {
      return validateRule(prepared, ids);
    } catch (err) {
      if (err instanceof DomainError) err.details.ruleIndex = index;
      throw err;
    }
  });
  out.sort((a, b) => (a.id < b.id ? -1 : a.id > b.id ? 1 : 0));
  return out;
}

export function ruleMatchesAt(rule, text, start) {
  // A rule source matches only as a run of whole grapheme clusters. Plain
  // String#startsWith is insufficient: it would let source "e" match the first
  // code unit of "é" (e + combining mark) and split a cluster.
  const list = graphemes(text);
  const at = graphemeIndexOf(text, start);
  if (at >= list.length || list[at].index !== start) return false;
  const parts = [];
  for (let k = 0; k < rule.sourceGraphemes; k++) {
    if (at + k >= list.length) return false;
    parts.push(list[at + k].segment);
  }
  if (parts.join('') !== rule.source) return false;
  if (rule.wholeWord && !wordBoundaryAt(text, start, start + rule.source.length)) return false;
  return true;
}

// ------------------------------ forward view ------------------------------

export function pickAt(rules, text, start) {
  let best = null;
  for (const rule of rules) {
    if (!ruleMatchesAt(rule, text, start)) continue;
    const candidate = { id: rule.id, graphemes: rule.sourceGraphemes, priority: rule.priority, index: start, rule };
    if (best === null || compareMatches(candidate, best) < 0) best = candidate;
  }
  return best;
}

// Returns one unit per emitted token. Every unit has [start,end) character
// offsets into `text`; a rule unit covers the whole rule source, an unencoded
// unit covers exactly one grapheme cluster.
export function encodeForward(text, rules) {
  const src = String(text);
  const norm = Array.isArray(rules) && rules.length && rules[0] && rules[0].sourceGraphemes !== undefined
    ? rules : normalizeRules(rules);
  const list = graphemes(src);
  const units = [];
  let pos = 0;
  while (pos < list.length) {
    const charStart = list[pos].index;
    const best = pickAt(norm, src, charStart);
    if (best) {
      const rule = best.rule;
      const endIdx = pos + rule.sourceGraphemes;
      const charEnd = endIdx < list.length ? list[endIdx].index : src.length;
      units.push({ kind: 'rule', ruleId: rule.id, source: rule.source, cells: rule.cells, start: charStart, end: charEnd });
      pos = endIdx;
    } else {
      const g = list[pos];
      units.push({ kind: 'unencoded', ruleId: null, source: g.segment, cells: g.segment, start: g.index, end: g.index + g.segment.length });
      pos += 1;
    }
  }
  // Defensive: every character must be covered exactly once.
  let cursor = 0;
  for (const u of units) {
    if (u.start !== cursor) fail('ENCODE_GAP', `编码区间不连续：${cursor} -> ${u.start}`);
    cursor = u.end;
  }
  if (cursor !== src.length) fail('ENCODE_GAP', '编码未覆盖整段原文');
  return units;
}

export function cellsOf(units) {
  return units.map((u) => u.cells).join('');
}

// ------------------------------ reverse view ------------------------------
// cells -> candidate interpretations. Never picks one silently.

function rulePreference(a, b) {
  if (a.cellsCodePoints !== b.cellsCodePoints) return b.cellsCodePoints - a.cellsCodePoints;
  if (a.priority !== b.priority) return b.priority - a.priority;
  return a.id < b.id ? -1 : a.id > b.id ? 1 : 0;
}

function optionAt(norm, text, list, i) {
  const options = [];
  const charStart = list[i].index;
  for (const rule of norm) {
    if (!text.startsWith(rule.cells, charStart)) continue;
    const charEnd = charStart + rule.cells.length;
    const endIdx = i + rule.cellsGraphemes;
    const expectedEnd = endIdx < list.length ? list[endIdx].index : text.length;
    if (expectedEnd !== charEnd) continue; // cells must end on a grapheme boundary
    options.push({ rule, span: rule.cellsGraphemes, charEnd });
  }
  options.sort((a, b) => rulePreference(a.rule, b.rule));
  return options;
}

function tokenCost(tokens) {
  let unencoded = 0;
  for (const t of tokens) if (t.kind === 'unencoded') unencoded++;
  return unencoded;
}

function betterTokens(a, b) {
  if (b === null) return true;
  const ua = tokenCost(a);
  const ub = tokenCost(b);
  if (ua !== ub) return ua < ub;
  return tokensKey(a) < tokensKey(b);
}

function tokensKey(tokens) {
  return tokens.map((t) => (t.kind === 'rule' ? `R:${t.ruleId}` : `U:${t.source}`)).join('|');
}

export function interpretCells(cellsText, rules, options = {}) {
  const existingSource = options.existingSource === undefined ? null : options.existingSource;
  const limit = options.limit || 32;
  const norm = Array.isArray(rules) && rules.length && rules[0] && rules[0].sourceGraphemes !== undefined
    ? rules : normalizeRules(rules);
  const text = String(cellsText);
  const list = graphemes(text);
  const n = list.length;

  const emptyTokens = [];
  if (n === 0) {
    return {
      cells: text,
      candidates: [{ source: '', tokens: [], ruleIds: [], unencodedCount: 0, matchesExisting: existingSource === '' }],
      existingLegal: existingSource !== null && existingSource === '',
      truncated: false,
    };
  }

  // DP from the end. Map<source, best tokens>.
  const table = new Array(n + 1);
  table[n] = new Map([['', []]]);
  for (let i = n - 1; i >= 0; i--) {
    const map = new Map();
    const literal = list[i].segment;
    for (const [tailSource, tailTokens] of table[i + 1]) {
      const tokens = [{ kind: 'unencoded', ruleId: null, source: literal, cells: literal, start: list[i].index, end: list[i].index + literal.length }].concat(tailTokens);
      map.set(literal + tailSource, tokens);
    }
    for (const option of optionAt(norm, text, list, i)) {
      const rule = option.rule;
      for (const [tailSource, tailTokens] of table[i + option.span]) {
        const tokens = [{
          kind: 'rule', ruleId: rule.id, source: rule.source, cells: rule.cells,
          wholeWord: rule.wholeWord, start: list[i].index, end: option.charEnd,
        }].concat(tailTokens);
        const source = rule.source + tailSource;
        const previous = map.get(source);
        if (betterTokens(tokens, previous || null)) map.set(source, tokens);
      }
    }
    table[i] = map;
  }

  const all = table[0];
  const ordered = [...all.entries()].sort((a, b) => {
    const ua = tokenCost(a[1]);
    const ub = tokenCost(b[1]);
    if (ua !== ub) return ua - ub;
    if (a[0] !== b[0]) return a[0] < b[0] ? -1 : 1;
    return 0;
  });

  let candidates = ordered.map(([source, tokens]) => ({
    source,
    tokens,
    ruleIds: tokens.filter((t) => t.kind === 'rule').map((t) => t.ruleId),
    unencodedCount: tokenCost(tokens),
    matchesExisting: existingSource !== null && source === existingSource,
  }));

  const truncated = candidates.length > limit;
  if (truncated) {
    const keep = candidates.slice(0, limit);
    if (existingSource !== null && !keep.some((c) => c.matchesExisting)) {
      const found = candidates.find((c) => c.matchesExisting);
      if (found) keep[keep.length - 1] = found;
    }
    candidates = keep;
  }
  const existingLegal = existingSource !== null && candidates.some((c) => c.matchesExisting);
  return { cells: text, candidates, existingLegal, truncated };
}

// ------------------------------- editing ----------------------------------
// Reverse editing works on the unit list. A single edit replaces one or more
// complete units; a range that would cut through a rule unit is rejected.

export function mapUnits(units, startUnit, endUnit, replacementSource, rules, options = {}) {
  const norm = Array.isArray(rules) && rules.length && rules[0] && rules[0].sourceGraphemes !== undefined
    ? rules : normalizeRules(rules);
  if (!Array.isArray(units)) fail('UNITS_SHAPE', '缺少当前单元列表');
  if (!Number.isSafeInteger(startUnit) || !Number.isSafeInteger(endUnit)) fail('EDIT_RANGE', '单元区间必须是整数');
  if (startUnit < 0 || endUnit > units.length || startUnit >= endUnit) {
    fail('EDIT_RANGE', `非法单元区间 [${startUnit}, ${endUnit})，共 ${units.length} 个单元`);
  }
  if (typeof replacementSource !== 'string') fail('EDIT_SOURCE', '替换原文必须是字符串');
  if (replacementSource.length === 0) fail('EDIT_SOURCE', '替换原文不能为空，删除请使用删除操作');

  const prefix = units.slice(0, startUnit).map((u) => u.source).join('');
  const suffix = units.slice(endUnit).map((u) => u.source).join('');
  const nextText = prefix + replacementSource + suffix;
  // Always re-encode from the new text. A reverse edit may merge or split
  // neighbouring units, so no old unit object is carried into the result.
  const nextUnits = encodeForward(nextText, norm);
  const cellLimit = options.cellLimit === undefined ? MAX_REVERSE_CELLS : options.cellLimit;
  if (nextUnits.length > cellLimit) fail('EDIT_TOO_LONG', `编辑后触读单元数为 ${nextUnits.length}，超过上限 ${cellLimit}`);
  const replacementUnits = encodeForward(replacementSource, norm);
  const editStartUnit = units.slice(0, startUnit).length;
  return {
    text: nextText,
    units: nextUnits,
    replacementUnits,
    replaced: { startUnit, endUnit, replacementSource, prefix, suffix },
    range: { start: prefix.length, end: prefix.length + replacementSource.length },
    editStartUnit,
    removedUnits: endUnit - startUnit,
    lostRuleIds: lostRuleIds(units, nextUnits),
  };
}

// Reverse write-back from a chosen interpretation. `tokens` must be exactly the
// tokens of one candidate; rebuilt cells are compared with the cells the user
// edited so that cases where cells have no legal interpretation are caught.
export function reverseEdit(cellsText, rules, chosenSource) {
  const norm = Array.isArray(rules) && rules.length && rules[0] && rules[0].sourceGraphemes !== undefined
    ? rules : normalizeRules(rules);
  const interpreted = interpretCells(cellsText, norm, { existingSource: chosenSource });
  const picked = interpreted.candidates.find((c) => c.source === chosenSource);
  if (!picked) fail('NO_CANDIDATE', `「${chosenSource}」不是这份 cells 的候选解释`);
  if (!interpreted.existingLegal && interpreted.candidates.length > 1) {
    // caller had an illegal old explanation; UI must ask before using any.
    throw confirmationRequiredError('必须由用户确认候选解释', { candidates: interpreted.candidates });
  }
  const rebuilt = cellsOf(picked.tokens);
  if (rebuilt !== cellsText) fail('NO_CANDIDATE', '候选解释无法回写为同一段 cells');
  return {
    source: chosenSource,
    tokens: picked.tokens,
    rebuiltCells: rebuilt,
    candidates: interpreted.candidates,
  };
}

// ------------------------- persisted document state ------------------------
// The saved document carries the rule version, the source text and every
// manual disambiguation choice. Reopening must reproduce the same views.

export function createDocument(input = {}) {
  const rules = Array.isArray(input.rules) ? input.rules : [];
  const text = typeof input.text === 'string' ? input.text : '';
  const choices = Array.isArray(input.choices) ? input.choices : [];
  return normalizeDocument({ schema: SCHEMA, rules, text, choices });
}

export function normalizeDocument(raw) {
  if (!raw || typeof raw !== 'object' || Array.isArray(raw)) fail('DOC_SHAPE', '文档必须是对象');
  if (raw.schema !== undefined && raw.schema !== SCHEMA) fail('DOC_SCHEMA', `未知 schema: ${raw.schema}`);
  const rules = Array.isArray(raw.rules) ? raw.rules : [];
  normalizeRules(rules); // validate only; keep author's original ordering
  if (typeof raw.text !== 'string') fail('DOC_TEXT', 'text 必须是字符串');
  const choices = Array.isArray(raw.choices) ? raw.choices.map(validateChoice) : [];
  const seen = new Set();
  for (const c of choices) {
    const key = `${c.cells}\u0000${c.source}`;
    if (seen.has(key)) fail('DOC_CHOICE_DUPLICATE', '人工消歧选择重复');
    seen.add(key);
  }
  return { schema: SCHEMA, rules: raw.rules, text: raw.text, choices };
}

function validateChoice(raw) {
  if (!raw || typeof raw !== 'object') fail('DOC_CHOICE', '消歧选择必须是对象');
  if (typeof raw.cells !== 'string' || raw.cells.length === 0) fail('DOC_CHOICE', '消歧选择缺少 cells');
  if (typeof raw.source !== 'string' || raw.source.length === 0) fail('DOC_CHOICE', '消歧选择缺少 source');
  if (raw.decidedAt !== undefined && typeof raw.decidedAt !== 'string') fail('DOC_CHOICE', 'decidedAt 必须是字符串');
  return {
    cells: raw.cells,
    source: raw.source,
    candidates: Array.isArray(raw.candidates) ? raw.candidates.map(String) : undefined,
    decidedAt: raw.decidedAt,
  };
}

export function lookupChoice(doc, cells) {
  const hit = (doc.choices || []).find((c) => c.cells === cells);
  return hit ? hit.source : null;
}

export function recordChoice(doc, cells, source, candidates, decidedAt) {
  const nextChoices = (doc.choices || []).filter((c) => c.cells !== cells);
  nextChoices.push({ cells, source, candidates: candidates ? candidates.map((c) => (typeof c === 'string' ? c : c.source)) : undefined, decidedAt: decidedAt || new Date().toISOString() });
  return { ...doc, choices: nextChoices };
}

export function documentFingerprint(doc) {
  return JSON.stringify({ rules: doc.rules, text: doc.text, choices: doc.choices || [] });
}

// ----------------------- mapping freshness checks --------------------------
// Re-encode a source text and prove that a stored unit list is the current
// mapping. Returns the fresh units and, when stale, where the divergence is.
// This is the guard used before any right-side write-back: after an adjacent
// edit breaks a whole-word rule, the old mapping is no longer current.
export function checkMapping(text, units, rules) {
  const norm = Array.isArray(rules) && rules.length && rules[0] && rules[0].sourceGraphemes !== undefined
    ? rules : normalizeRules(rules);
  const fresh = encodeForward(text, norm);
  const old = Array.isArray(units) ? units : [];
  const mismatch = [];
  const len = Math.max(old.length, fresh.length);
  for (let i = 0; i < len; i++) {
    const a = old[i];
    const b = fresh[i];
    if (!a || !b || a.kind !== b.kind ||
        (a.kind === 'rule' && a.ruleId !== b.ruleId) ||
        (a.kind === 'unencoded' && a.source !== b.source) ||
        (a.kind === 'rule' && (a.start !== b.start || a.end !== b.end))) {
      mismatch.push({ index: i, before: a ? tokenLabel(a) : null, after: b ? tokenLabel(b) : null });
    }
  }
  return { current: mismatch.length === 0, fresh, mismatch, lostRuleIds: lostRuleIds(old, fresh) };
}

function tokenLabel(u) {
  return u.kind === 'rule' ? `rule:${u.ruleId}` : `unencoded:${u.source}`;
}

function lostRuleIds(old, fresh) {
  const freshIds = new Set(fresh.filter((u) => u.kind === 'rule').map((u) => u.ruleId));
  const lost = new Set();
  for (const u of old) if (u.kind === 'rule' && !freshIds.has(u.ruleId)) lost.add(u.ruleId);
  return [...lost].sort();
}

export function assertCurrentMapping(text, units, rules) {
  const result = checkMapping(text, units, rules);
  if (!result.current) {
    const detail = result.mismatch.map((m) => `#${m.index} ${m.before || '∅'} -> ${m.after || '∅'}`).join(', ');
    throw staleMappingError(`映射已过期：${detail}`);
  }
  return result.fresh;
}

// Left-pane edit: arbitrary text range, snapped to grapheme cluster boundaries.
export function editSourceText(text, units, rules, charRange, replacement, options = {}) {
  if (!charRange || !Number.isSafeInteger(charRange.start) || !Number.isSafeInteger(charRange.end)) {
    fail('EDIT_RANGE', '原文区间必须是整数');
  }
  if (charRange.start < 0 || charRange.end > text.length || charRange.start > charRange.end) {
    fail('EDIT_RANGE', `非法原文区间 [${charRange.start}, ${charRange.end})`);
  }
  if (typeof replacement !== 'string') fail('EDIT_SOURCE', '替换原文必须是字符串');
  const list = graphemes(text);
  for (const offset of [charRange.start, charRange.end]) {
    if (offset === 0 || offset === text.length) continue;
    if (!list.some((g) => g.index === offset)) {
      fail('EDIT_GRAPHEME', `原文区间端点 ${offset} 不在字素簇边界上`);
    }
  }
  const newText = text.slice(0, charRange.start) + replacement + text.slice(charRange.end);
  const before = Array.isArray(units) ? units : encodeForward(text, rules);
  const after = encodeForward(newText, rules);
  const lost = lostRuleIds(before, after);
  const cellLimit = options.cellLimit === undefined ? MAX_REVERSE_CELLS : options.cellLimit;
  if (after.length > cellLimit) fail('EDIT_TOO_LONG', `原文编辑后单元数为 ${after.length}，超过上限 ${cellLimit}`);
  return {
    text: newText,
    units: after,
    lostRuleIds: lost,
    // Any interpretation stored for the affected cells must be re-confirmed.
    invalidatesChoices: lost.length > 0 || newText !== text,
  };
}

// Reverse write-back guard. Before mapping units back into the source, prove
// the unit list is still the current encoding of `sourceText`. After a nearby
// left-pane edit broke a whole-word rule this fails; callers must re-encode and
// show the user the recalculated units instead of reusing the old mapping.
export function mapUnitsChecked(sourceText, units, rules, startUnit, endUnit, replacementSource) {
  const check = checkMapping(sourceText, units, rules);
  if (!check.current) {
    throw staleMappingError(
      `旧映射已过期，不能用于反向写回。失效单元：${check.mismatch.map((m) => `#${m.index}`).join(', ')}` +
      (check.lostRuleIds.length ? `；失效规则：${check.lostRuleIds.join(', ')}` : ''),
    );
  }
  return mapUnits(units, startUnit, endUnit, replacementSource, rules);
}

// Recompute a word after an adjacent edit. Used by the UI when a whole-word
// rule stops matching: every unit whose source range overlaps or touches the
// edited range is rebuilt, and interpretations for affected cells are flagged.
export function recomputeAffectedWords(textBefore, textAfter, unitsAfter, rules, changedRange) {
  const check = checkMapping(textAfter, unitsAfter, rules);
  const affected = [];
  if (!unitsAfter || unitsAfter.length === 0) return { affected, invalidates: [] };
  for (let i = 0; i < unitsAfter.length; i++) {
    const u = unitsAfter[i];
    const touches = u.end >= changedRange.start && u.start <= changedRange.end;
    if (touches) affected.push({ index: i, ruleId: u.ruleId, source: u.source, start: u.start, end: u.end });
  }
  return {
    affected,
    invalidates: check.lostRuleIds,
    current: check.current,
    units: encodeForward(textAfter, rules),
  };
}

// Change range between two strings, compared cluster by cluster.
// Offsets are code-unit offsets suitable for String#slice and always land on
// grapheme-cluster boundaries of both strings.
export function changeRange(beforeText, afterText) {
  const beforeSrc = String(beforeText);
  const afterSrc = String(afterText);
  const before = graphemes(beforeSrc);
  const after = graphemes(afterSrc);
  let prefixClusters = 0;
  while (prefixClusters < before.length && prefixClusters < after.length &&
         before[prefixClusters].segment === after[prefixClusters].segment) prefixClusters++;
  let suffixClusters = 0;
  while (suffixClusters < before.length - prefixClusters &&
         suffixClusters < after.length - prefixClusters &&
         before[before.length - 1 - suffixClusters].segment === after[after.length - 1 - suffixClusters].segment) {
    suffixClusters++;
  }
  const offsetAt = (list, count, src) => (count < list.length ? list[count].index : src.length);
  const start = offsetAt(before, prefixClusters, beforeSrc);
  const beforeEnd = offsetAt(before, before.length - suffixClusters, beforeSrc);
  const afterEnd = offsetAt(after, after.length - suffixClusters, afterSrc);
  return {
    start,
    beforeEnd,
    afterEnd,
    beforeText: beforeSrc.slice(start, beforeEnd),
    afterText: afterSrc.slice(start, afterEnd),
    removedClusters: before.length - prefixClusters - suffixClusters,
    insertedClusters: after.length - prefixClusters - suffixClusters,
    isInsertion: beforeEnd === start,
    isDeletion: afterEnd === start,
    prefixText: beforeSrc.slice(0, start),
    suffixText: beforeSrc.slice(beforeEnd),
  };
}

// Context-aware reverse interpretation for a cells range that sits between a
// fixed prefix and suffix. Every tokenisation of the replacement cells is
// tried; a candidate is only offered if re-encoding the whole text yields the
// requested cells for the replaced range and leaves the prefix/suffix unit maps
// exactly as they are. This makes stale-by-adjacency (for example a whole-word
// rule losing its boundary) visible instead of silently producing a different
// mapping.
// Enumerate every tokenisation of a cells string, not just one preferred
// tokenisation per source. Context checks need the alternative tokenisations
// (for example ab-any vs a-any) because re-encoding together with neighbours
// can make one tokenisation match the requested cells and the other not.
export function interpretAllTokens(cellsText, rules, options = {}) {
  const norm = Array.isArray(rules) && rules.length && rules[0] && rules[0].sourceGraphemes !== undefined
    ? rules : normalizeRules(rules);
  const text = String(cellsText);
  const list = graphemes(text);
  const n = list.length;
  const limit = options.limit || 128;
  const out = [];
  const seen = new Set();
  const stack = [{ i: 0, tokens: [], source: '' }];
  while (stack.length > 0) {
    const st = stack.pop();
    if (st.i >= n) {
      const key = st.tokens.map((t) => (t.kind === 'rule' ? 'R:' + t.ruleId : 'U:' + t.source)).join('|');
      // Deduplicate by tokenisation, not by source: two different rule tables
      // can produce the same source but re-encode differently in context.
      if (!seen.has(key)) {
        seen.add(key);
        out.push({
          source: st.source,
          tokens: st.tokens,
          ruleIds: st.tokens.filter((t) => t.kind === 'rule').map((t) => t.ruleId),
        });
      }
      continue;
    }
    const pos = list[st.i].index;
    const here = optionAt(norm, text, list, st.i).slice().reverse();
    stack.push({
      i: st.i + 1,
      tokens: st.tokens.concat([{
        kind: 'unencoded', ruleId: null, source: list[st.i].segment, cells: list[st.i].segment,
        start: pos, end: pos + list[st.i].segment.length,
      }]),
      source: st.source + list[st.i].segment,
    });
    for (const option of here) {
      const rule = option.rule;
      stack.push({
        i: st.i + option.span,
        tokens: st.tokens.concat([{
          kind: 'rule', ruleId: rule.id, source: rule.source, cells: rule.cells,
          start: pos, end: option.charEnd,
        }]),
        source: st.source + rule.source,
      });
    }
    if (out.length > limit) break;
  }
  return out;
}

export function interpretInContext(prefixText, suffixText, replacementCells, rules, existingSource, options = {}) {
  const norm = Array.isArray(rules) && rules.length && rules[0] && rules[0].sourceGraphemes !== undefined
    ? rules : normalizeRules(rules);
  const prefix = String(prefixText);
  const suffix = String(suffixText);
  const replacement = String(replacementCells);
  // Expected unit maps of the untouched sides. The caller passes the actual
  // old units when it has them; encoding the prefix in isolation would wrongly
  // grant a whole-word rule an end-of-text boundary. Falling back to isolated
  // encoding is only for direct API use without a known mapping.
  const headUnits = options.headUnits || encodeForward(prefix, norm);
  const tailUnits = options.tailUnits || encodeForward(suffix, norm);
  const all = interpretAllTokens(replacement, norm, { limit: 256 });
  const kept = [];
  const rejected = [];
  const same = (a, b) => a.kind === b.kind &&
    (a.kind === 'rule' ? a.ruleId === b.ruleId : (a.source === b.source && a.cells === b.cells));
  for (const candidate of all) {
    const nextText = prefix + candidate.source + suffix;
    const nextUnits = encodeForward(nextText, norm);
    const prefixLen = prefix.length;
    const endLen = prefixLen + candidate.source.length;
    const reason = (msg) => { rejected.push({ source: candidate.source, ruleIds: candidate.ruleIds, reason: msg }); };
    const straddle = nextUnits.find((u) =>
      (u.start < prefixLen && u.end > prefixLen) || (u.start < endLen && u.end > endLen));
    if (straddle) { reason(`规则 ${straddle.ruleId || straddle.source} 跨过替换区间边界`); continue; }
    const head = nextUnits.filter((u) => u.end <= prefixLen);
    const middle = nextUnits.filter((u) => u.start >= prefixLen && u.end <= endLen);
    const tail = nextUnits.filter((u) => u.start >= endLen);
    if (head.length !== headUnits.length) { reason('前缀的单元数量改变'); continue; }
    if (tail.length !== tailUnits.length) { reason('后缀的单元数量改变'); continue; }
    let bad = null;
    for (let i = 0; i < head.length && !bad; i++) {
      if (!same(head[i], headUnits[i])) bad = `前缀单元 #${i} 的映射改变（旧规则 ${headUnits[i].ruleId || headUnits[i].source}）`;
    }
    for (let i = 0; i < tail.length && !bad; i++) {
      if (!same(tail[i], tailUnits[i])) bad = `后缀单元 #${i} 的映射改变（旧规则 ${tailUnits[i].ruleId || tailUnits[i].source}）`;
    }
    if (bad) { reason(bad); continue; }
    if (middle.length === 0 || middle[0].start !== prefixLen || middle[middle.length - 1].end !== endLen) {
      reason('替换区间没有被完整单元覆盖'); continue;
    }
    const middleCells = middle.map((u) => u.cells).join('');
    if (middleCells !== replacement) {
      reason('该原文在当前上下文中得到的 cells 与输入不同'); continue;
    }
    kept.push({
      ...candidate,
      nextText,
      nextUnits,
      contextCurrent: true,
      matchesExisting: existingSource !== null && candidate.source === existingSource,
      unencodedCount: candidate.tokens.filter((t) => t.kind !== 'rule').length,
    });
  }
  const bySource = [];
  const seenSource = new Set();
  for (const c of kept) {
    if (seenSource.has(c.source)) continue;
    seenSource.add(c.source);
    bySource.push(c);
  }
  const existingLegal = bySource.some((c) => c.matchesExisting);
  return {
    cells: replacement,
    previousSource: existingSource,
    candidates: bySource,
    rejected,
    existingLegal,
    truncated: false,
    prefixText: prefix,
    suffixText: suffix,
  };
}

// Resolve a right-pane cells edit with context: keep an existing source when it
// is still legal, otherwise require explicit confirmation.
export function resolveCellsEdit(prefixText, suffixText, replacementCells, rules, previousSource, options = {}) {
  const ctx = interpretInContext(prefixText, suffixText, replacementCells, rules, previousSource, options);
  if (previousSource !== null && ctx.existingLegal) {
    return { decision: 'keep', reason: '已有原文仍是合法解释，默认保留', ...ctx };
  }
  if (ctx.candidates.length === 1 && previousSource === null) {
    return { decision: 'accept', reason: '唯一候选', ...ctx };
  }
  if (ctx.candidates.length === 1 && previousSource !== null) {
    return { decision: 'confirm', reason: '已有原文解释不再合法，只有一个新候选，也需确认', ...ctx };
  }
  if (ctx.candidates.length === 0) {
    fail('NO_LEGAL_CANDIDATE', '这段 cells 在当前上下文中没有合法的原文解释', {
      cells: replacementCells, previousSource, rejected: ctx.rejected,
    });
  }
  return { decision: 'confirm', reason: '对应多种原文，需要人工确认', ...ctx };
}
