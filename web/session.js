// State machine for the two-view editor. Pure: no DOM, no network. app.js only
// renders it; test/checks.mjs drives the same operations.

import {
  SCHEMA, encodeForward, cellsOf, normalizeRules, mapUnitsChecked, checkMapping,
  changeRange, graphemes, resolveCellsEdit, recordChoice, interpretCells,
  DomainError, MAX_REVERSE_CELLS,
} from './core.js';

export function canonicalRulesVersion(rules) {
  const norm = normalizeRules(rules);
  return 'local:v1:' + JSON.stringify(norm.map((r) => [r.id, r.source, r.cells, r.priority, r.wholeWord]));
}

export function createSession(input = {}) {
  // Canonicalise the rule table once: synthesize ids for author files that
  // omit them, drop unknown fields, and keep a stable order. The stored
  // document and the saved rules therefore agree on reopening.
  const rules = normalizeRules(input.rules || []).map((r) => ({
    id: r.id, source: r.source, cells: r.cells, priority: r.priority, wholeWord: r.wholeWord,
  }));
  const doc = {
    schema: SCHEMA,
    id: input.id || 'course-demo',
    name: input.name || '缩写反译演示',
    rules,
    text: typeof input.text === 'string' ? input.text : '',
    choices: (input.choices || []).map((c) => ({ ...c })),
    rulesVersion: input.rulesVersion || canonicalRulesVersion(rules),
  };
  return {
    doc,
    revision: 0,
    unitRevision: 0,
    pending: null,
    lastEvent: null,
    notices: [],
  };
}

export function derive(session) {
  const units = encodeForward(session.doc.text, session.doc.rules);
  return {
    text: session.doc.text,
    units,
    cells: cellsOf(units),
    rulesVersion: session.doc.rulesVersion,
    revision: session.revision,
    unitRevision: session.unitRevision,
    pending: session.pending,
    notices: session.notices,
  };
}

export function unitTrace(session, index) {
  const units = encodeForward(session.doc.text, session.doc.rules);
  const u = units[index];
  if (!u) throw new DomainError('UNIT_INDEX', `没有第 ${index} 个触读单元`);
  return {
    index,
    kind: u.kind,
    ruleId: u.ruleId,
    source: u.source,
    cells: u.cells,
    start: u.start,
    end: u.end,
    sourceSlice: session.doc.text.slice(u.start, u.end),
    graphemes: u.kind === 'rule'
      ? Array.from(new Intl.Segmenter(undefined, { granularity: 'grapheme' }).segment(u.source)).length
      : 1,
    selectableAsWhole: true,
  };
}

function bump(session, event) {
  session.revision += 1;
  session.unitRevision += 1;
  session.lastEvent = event;
}

// Left-pane edit. The old unit list is never consulted for reverse write-back
// afterwards: callers must use derive(session) to get the recomputed units.
export function editSource(session, charRange, replacement, options = {}) {
  const rules = session.doc.rules;
  const oldUnits = encodeForward(session.doc.text, rules);
  for (const offset of [charRange.start, charRange.end]) {
    if (offset === 0 || offset === session.doc.text.length) continue;
    const parts = graphemes(session.doc.text);
    if (!parts.some((g) => g.index === offset)) {
      throw new DomainError('EDIT_GRAPHEME', `原文区间端点 ${offset} 不在字素簇边界上`);
    }
  }
  if (options.requireContiguity) {
    // Right-hand selections must cover exactly a run of complete mapping units.
    for (const u of oldUnits) {
      if ((charRange.start > u.start && charRange.start < u.end) ||
          (charRange.end > u.start && charRange.end < u.end)) {
        throw new DomainError('SPLIT_RULE', '选区截断了缩写单元，缩写不能拆开选择');
      }
    }
  }
  const nextText = session.doc.text.slice(0, charRange.start) + replacement + session.doc.text.slice(charRange.end);
  const change = changeRange(session.doc.text, nextText);
  const nextUnits = encodeForward(nextText, rules);
  if (nextUnits.length > MAX_REVERSE_CELLS) {
    throw new DomainError('EDIT_TOO_LONG', `编辑后触读单元数为 ${nextUnits.length}，超过上限 ${MAX_REVERSE_CELLS}`);
  }
  const oldRuleIds = new Set(oldUnits.filter((u) => u.kind === 'rule').map((u) => u.ruleId));
  const newRuleIds = new Set(nextUnits.filter((u) => u.kind === 'rule').map((u) => u.ruleId));
  const lostRuleIds = [...oldRuleIds].filter((id) => !newRuleIds.has(id)).sort();
  // Units that kept their source text but changed mapping (e.g. a whole-word
  // rule losing its boundary somewhere else in the word) are also stale.
  const changedUnits = unitDelta(oldUnits, nextUnits, change);
  const affected = nextUnits
    .map((u, index) => ({ index, ...u }))
    .filter((u) => u.end >= charRange.start && u.start <= charRange.start + replacement.length);
  const now = new Date().toISOString();
  const orphans = [];
  for (const choice of session.doc.choices) {
    const stillLegal = interpretCells(choice.cells, rules).candidates.some((c) => c.source === choice.source);
    if (!stillLegal && !orphans.includes(choice.cells)) orphans.push(choice.cells);
    choice.lastVerifiedAt = now;
  }
  session.doc.text = nextText;
  session.pending = null;
  bump(session, {
    type: 'source-edit',
    range: charRange,
    replacement,
    change,
    lostRuleIds,
    changedUnits,
    affected,
    orphanedChoices: orphans,
  });
  const stale = lostRuleIds.length > 0 || changedUnits.length > 0;
  session.notices = [{
    kind: stale ? 'stale' : 'info',
    text: lostRuleIds.length
      ? `相邻改动使整词规则失效：${lostRuleIds.join(', ')}。右侧已按新原文重算。`
      : changedUnits.length
        ? `相邻改动使 ${changedUnits.map((c) => '#' + c.index).join(', ')} 的映射改变；旧区间不得反译。`
        : '右侧触读单元已按新原文重算。',
  }];
  return derive(session);
}

// Select units [startUnit,endUnit) and replace their source with `source`.
// This is a left-to-right (source) edit driven by the right-hand selection.
export function editUnitsFromRight(session, startUnit, endUnit, source) {
  const units = encodeForward(session.doc.text, session.doc.rules);
  if (startUnit < 0 || endUnit > units.length || startUnit >= endUnit) {
    throw new DomainError('EDIT_RANGE', `非法单元区间 [${startUnit}, ${endUnit})`);
  }
  // "缩写不能拆开选择": every selected unit is a complete mapping unit, and
  // the range itself cannot start/end inside a rule source. Unit indices are
  // inherently whole, so only a rule whose source is split across adjacent
  // units could violate this; rule sources never span units by construction.
  const prefix = units.slice(0, startUnit).map((u) => u.source).join('');
  const original = units.slice(startUnit, endUnit).map((u) => u.source).join('');
  const suffix = units.slice(endUnit).map((u) => u.source).join('');
  const charRange = { start: prefix.length, end: prefix.length + original.length };
  return editSource(session, charRange, source, { requireContiguity: true });
}

// Right-pane edit: replacement cells for a whole-unit range. Returns either a
// committed derived state or a pending confirmation request.
export function beginCellsEdit(session, startUnit, endUnit, replacementCells) {
  const units = encodeForward(session.doc.text, session.doc.rules);
  if (startUnit < 0 || endUnit > units.length || startUnit >= endUnit) {
    throw new DomainError('EDIT_RANGE', `非法单元区间 [${startUnit}, ${endUnit})`);
  }
  const prefix = units.slice(0, startUnit).map((u) => u.source).join('');
  const oldSource = units.slice(startUnit, endUnit).map((u) => u.source).join('');
  const suffix = units.slice(endUnit).map((u) => u.source).join('');
  // The untouched side mappings come from the current text, not from encoding
  // the bare prefix/suffix: encoding "ab" alone would grant a whole-word rule an
  // end-of-text boundary it does not have in the real document.
  const headUnits = units.slice(0, startUnit);
  const tailUnits = units.slice(endUnit);
  // "已有原文" means the source currently mapped to this unit. A manual choice
  // recorded for the same cells elsewhere does not override local context.
  const previousSource = oldSource;
  let plan;
  try {
    plan = resolveCellsEdit(prefix, suffix, replacementCells, session.doc.rules, previousSource, {
      headUnits,
      tailUnits,
    });
  } catch (err) {
    if (err instanceof DomainError && err.code === 'CONFIRMATION_REQUIRED') {
      plan = { decision: 'confirm', reason: err.message, candidates: err.details.candidates || [], cells: replacementCells, existingLegal: false };
    } else {
      throw err;
    }
  }
  if (plan.decision === 'keep' || plan.decision === 'accept') {
    const source = plan.decision === 'keep' ? previousSource : plan.candidates[0].source;
    return commitSource(session, prefix, suffix, source, {
      type: 'cells-edit',
      decision: plan.decision,
      cells: replacementCells,
      source,
      previousSource,
      candidates: plan.candidates,
    });
  }
  session.pending = {
    kind: 'cells',
    startUnit,
    endUnit,
    prefix,
    suffix,
    cells: replacementCells,
    previousSource,
    reason: plan.reason,
    candidates: plan.candidates,
    rejected: plan.rejected || [],
    createdAt: new Date().toISOString(),
  };
  bump(session, { type: 'cells-edit-pending', cells: replacementCells, candidates: plan.candidates });
  session.notices = plan.candidates.length
    ? [{ kind: 'confirm', text: '这段触读单元对应多种原文，请确认。' }]
    : [{ kind: 'stale', text: plan.reason || '没有合法候选。' }];
  return derive(session);
}

function commitSource(session, prefix, suffix, source, event) {
  const nextText = prefix + source + suffix;
  const nextUnits = encodeForward(nextText, session.doc.rules);
  const before = new Set(encodeForward(session.doc.text, session.doc.rules).filter((u) => u.kind === 'rule').map((u) => u.ruleId));
  const after = new Set(nextUnits.filter((u) => u.kind === 'rule').map((u) => u.ruleId));
  const lostRuleIds = [...before].filter((id) => !after.has(id)).sort();
  session.doc.text = nextText;
  session.pending = null;
  bump(session, { ...event, lostRuleIds });
  session.notices = [{ kind: lostRuleIds.length ? 'stale' : 'info', text: lostRuleIds.length ? `规则失效：${lostRuleIds.join(', ')}` : '已按当前映射写回原文。' }];
  return derive(session);
}

// The user resolves a pending ambiguity explicitly. `source` must be one of
// the listed candidates; confirming never picks the first candidate by itself.
export function confirmPending(session, source) {
  if (!session.pending || session.pending.kind !== 'cells') {
    throw new DomainError('NO_PENDING', '没有待确认的触读改动');
  }
  const pending = session.pending;
  if (!pending.candidates.some((c) => c.source === source)) {
    throw new DomainError('NOT_A_CANDIDATE', `「${source}」不是候选解释`);
  }
  const decidedAt = new Date().toISOString();
  session.doc.choices = recordChoice(
    session.doc,
    pending.cells,
    source,
    pending.candidates.map((c) => c.source),
    decidedAt,
  ).choices;
  return commitSource(session, pending.prefix, pending.suffix, source, {
    type: 'cells-edit-confirmed',
    cells: pending.cells,
    source,
    candidates: pending.candidates.map((c) => c.source),
    previousSource: pending.previousSource,
  });
}

// Compare the untouched head/tail of the old unit list with the new one.
function unitDelta(oldUnits, nextUnits, change) {
  const same = (a, b) => a.kind === b.kind &&
    (a.kind === 'rule' ? a.ruleId === b.ruleId : a.source === b.source);
  const changes = [];
  const head = oldUnits.filter((u) => u.end <= change.start);
  const nextHead = nextUnits.filter((u) => u.end <= change.start);
  const headCount = Math.min(head.length, nextHead.length);
  for (let i = 0; i < headCount; i++) {
    if (!same(head[i], nextHead[i])) changes.push({ index: i, before: tokenLabel(head[i]), after: tokenLabel(nextHead[i]) });
  }
  const tail = oldUnits.filter((u) => u.start >= change.beforeEnd);
  const nextTail = nextUnits.filter((u) => u.start >= change.afterEnd);
  const tailCount = Math.min(tail.length, nextTail.length);
  for (let i = 0; i < tailCount; i++) {
    if (!same(tail[i], nextTail[i])) changes.push({ index: 'tail:' + i, before: tokenLabel(tail[i]), after: tokenLabel(nextTail[i]) });
  }
  return changes;
}

function tokenLabel(u) {
  return u.kind === 'rule' ? 'rule:' + u.ruleId : 'unencoded:' + u.source;
}

export function cancelPending(session) {
  if (!session.pending) return derive(session);
  session.pending = null;
  bump(session, { type: 'cells-edit-cancelled' });
  session.notices = [{ kind: 'info', text: '已取消，右侧恢复为当前原文的映射。' }];
  return derive(session);
}

// Freshness guard used before any write-back of an externally held unit list.
export function writeBackGuard(session, units, startUnit, endUnit, source) {
  return mapUnitsChecked(session.doc.text, units, session.doc.rules, startUnit, endUnit, source);
}

export function mappingStatus(session, units) {
  return checkMapping(session.doc.text, units, session.doc.rules);
}
