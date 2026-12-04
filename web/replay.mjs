// replay.mjs — the INDEPENDENT witness replayer for the borrowing-graph
// language.
//
// This file is a from-scratch JavaScript interpreter: it has its own
// condition parser, its own graph state and its own step loop. It does NOT
// import or call the Go analyzer (nor any analysis/propagation code). The
// browser "独立重放" button and test/checks.mjs both use this module to verify
// that a minimal witness really reproduces the reported violation at the
// reported location.

'use strict';

// ---------------------------------------------------------------------------
// Condition grammar: or := and ("or" and)* ; and := not ("and" not)* ;
// not := "not" not | primary ; primary := "(" or ")" | ident | true|false
// ---------------------------------------------------------------------------

export function parseCondition(raw) {
  const src = String(raw ?? '').trim();
  if (!src) throw new Error('条件为空');
  let pos = 0;

  const skipWs = () => {
    while (pos < src.length && /\s/.test(src[pos])) pos++;
  };
  const readIdent = () => {
    skipWs();
    const start = pos;
    if (pos >= src.length || !/[A-Za-z_]/.test(src[pos])) return null;
    pos++;
    while (pos < src.length && /[A-Za-z0-9_]/.test(src[pos])) pos++;
    return src.slice(start, pos);
  };
  const readKeyword = () => {
    const start = pos;
    const name = readIdent();
    if (name === null) { pos = start; return null; }
    const low = name.toLowerCase();
    if (['and', 'or', 'not', 'true', 'false'].includes(low)) return low;
    pos = start;
    return null;
  };

  function parseOr() {
    let left = parseAnd();
    for (;;) {
      const start = pos;
      const kw = readKeyword();
      if (kw !== 'or') { pos = start; return left; }
      const right = parseAnd();
      left = { type: 'bin', op: 'or', l: left, r: right };
    }
  }
  function parseAnd() {
    let left = parseNot();
    for (;;) {
      const start = pos;
      const kw = readKeyword();
      if (kw !== 'and') { pos = start; return left; }
      const right = parseNot();
      left = { type: 'bin', op: 'and', l: left, r: right };
    }
  }
  function parseNot() {
    const start = pos;
    const kw = readKeyword();
    if (kw === 'not') return { type: 'not', e: parseNot() };
    pos = start;
    return parsePrimary();
  }
  function parsePrimary() {
    skipWs();
    if (pos >= src.length) throw new Error('条件表达式不完整');
    if (src[pos] === '(') {
      pos++;
      const e = parseOr();
      skipWs();
      if (src[pos] !== ')') throw new Error('条件缺少右括号 )');
      pos++;
      return e;
    }
    if (src[pos] === ')') throw new Error('条件出现多余的右括号 )');
    const name = readIdent();
    if (name === null) throw new Error(`条件在位置 ${pos + 1} 附近需要 flag 名或括号`);
    const low = name.toLowerCase();
    if (low === 'true') return { type: 'lit', v: true };
    if (low === 'false') return { type: 'lit', v: false };
    return { type: 'flag', name };
  }

  const expr = parseOr();
  skipWs();
  if (pos < src.length) throw new Error(`条件「${raw}」在位置 ${pos + 1} 附近有多余内容`);
  const refs = [];
  (function collect(e) {
    if (e.type === 'flag') refs.push(e.name);
    else if (e.type === 'not') collect(e.e);
    else if (e.type === 'bin') { collect(e.l); collect(e.r); }
  })(expr);
  return { raw: src, expr, refs: [...new Set(refs)].sort() };
}

function evalExpr(e, vals) {
  if (e.type === 'lit') return e.v;
  if (e.type === 'flag') return !!vals[e.name];
  if (e.type === 'not') return !evalExpr(e.e, vals);
  const l = evalExpr(e.l, vals);
  const r = evalExpr(e.r, vals);
  return e.op === 'and' ? l && r : l || r;
}

// ---------------------------------------------------------------------------
// Document helpers (independent of editor-core)
// ---------------------------------------------------------------------------

const IDENT = /^[A-Za-z_][A-Za-z0-9_]*$/;
const OPS = new Set(['own', 'shared', 'mut', 'read', 'write', 'end', 'move']);

export function parseInstruction(line) {
  const toks = String(line ?? '').trim().split(/\s+/).filter(Boolean);
  if (toks.length === 0) throw new Error('空指令');
  const op = toks[0].toLowerCase();
  if (!OPS.has(op)) throw new Error(`未知指令「${toks[0]}」`);
  const a = toks.slice(1);
  const needIdent = (s) => IDENT.test(s);
  if (op === 'own' || op === 'read' || op === 'write' || op === 'end') {
    if (a.length !== 1 || !needIdent(a[0])) throw new Error(`用法: ${op} <名称>`);
    return { op, args: a };
  }
  if (op === 'shared' || op === 'mut' || op === 'move') {
    if (a.length !== 3 || a[1].toLowerCase() !== 'as' || !needIdent(a[0]) || !needIdent(a[2])) {
      throw new Error(`用法: ${op} <源> as <名称>`);
    }
    // Keep the raw token layout (args[0]=source, args[1]='as', args[2]=target),
    // matching the Go parser's Instr.Args.
    return { op, args: a };
  }
  throw new Error('不可达');
}

// Assign stable paths and leaf sequence numbers (DFS pre-order, both
// branches). String leaves are replaced in place by annotated wrapper objects
// so every node can carry its location metadata.
export function assignLocations(doc) {
  let seq = 0;
  const walk = (nodes, prefix, depth) => {
    nodes.forEach((node, i) => {
      const path = `${prefix}[${i}]`;
      if (typeof node === 'string') {
        nodes[i] = { __leaf: node, __path: path, __seq: ++seq, __depth: depth };
        return;
      }
      node.__path = path;
      node.__depth = depth;
      if (typeof node === 'object' && node !== null && typeof node.if === 'string') {
        walk(node.then ?? (node.then = []), `${path}.then`, depth + 1);
        walk(node.else ?? (node.else = []), `${path}.else`, depth + 1);
      } else {
        node.__seq = ++seq;
      }
    });
  };
  walk(doc.program ?? (doc.program = []), 'program', 0);
  return doc;
}

export function effectiveFlags(doc) {
  const set = new Set(Array.isArray(doc.flags) ? doc.flags : []);
  const walk = (nodes) => {
    for (const n of nodes) {
      if (typeof n === 'object' && n !== null && typeof n.if === 'string') {
        for (const r of parseCondition(n.if).refs) set.add(r);
        walk(n.then ?? []);
        walk(n.else ?? []);
      }
    }
  };
  walk(doc.program ?? []);
  return [...set].filter((f) => IDENT.test(f) && !['and', 'or', 'not', 'true', 'false'].includes(f.toLowerCase())).sort();
}

// Canonical enumeration order: sorted flag IDs, false before true (lexicographic).
export function enumerateAssignments(flags) {
  const out = [];
  const rec = (i, a) => {
    if (i === flags.length) { out.push({ ...a }); return; }
    a[flags[i]] = false; rec(i + 1, a);
    a[flags[i]] = true; rec(i + 1, a);
  };
  rec(0, {});
  return out;
}

// ---------------------------------------------------------------------------
// The interpreter
// ---------------------------------------------------------------------------

function cloneAssignment(flags, a) {
  const out = {};
  for (const f of flags) out[f] = !!(a && a[f]);
  return out;
}

export function replayDocument(doc, assignment = {}) {
  // Work on a shallow structural clone so location annotations do not leak.
  const work = JSON.parse(JSON.stringify(doc));
  assignLocations(work);
  const flags = effectiveFlags(work);
  const vals = cloneAssignment(flags, assignment);

  const bindings = new Map(); // id -> binding
  const order = [];
  const names = new Map(); // active name -> id
  let nextID = 0;
  let no = 0;
  const steps = [];
  const diagnostics = [];

  const get = (name) => (names.has(name) ? bindings.get(names.get(name)) : null);
  const activeKids = (b) => b.children.map((id) => bindings.get(id)).filter((c) => c && c.active);
  const isFrozen = (b) => b.kind === 'mut' && activeKids(b).length > 0;

  function snapshot() {
    return {
      bindings: order.map((id) => {
        const b = bindings.get(id);
        let status = b.kind;
        if (!b.active) status = b.reason === 'moved' ? 'moved' : 'ended';
        else if (isFrozen(b)) status = 'frozen';
        return {
          id: b.id, name: b.name, kind: b.kind, status, active: b.active,
          parentId: b.parentId || 0,
          parentName: b.parentId ? bindings.get(b.parentId)?.name ?? '' : '',
          childIds: [...b.children],
          childNames: b.children.map((cid) => bindings.get(cid)?.name).filter(Boolean),
          bornPath: b.born.path, bornSeq: b.born.seq,
        };
      }),
    };
  }

  function record(loc, op, ok, code, message, extra = {}) {
    no += 1;
    const step = {
      no, seq: loc.seq || 0, path: loc.path, text: loc.text, op,
      depth: loc.depth || 0, ok, ...(code ? { code } : {}), ...(message ? { message } : {}),
      state: snapshot(), ...extra,
    };
    steps.push(step);
    if (!ok) diagnostics.push({ seq: step.seq, path: step.path, text: step.text, op, code, message });
    return step;
  }

  function addBinding(name, kind, parent, loc) {
    nextID += 1;
    const b = { id: nextID, name, kind, active: true, reason: '', parentId: parent ? parent.id : 0, children: [], born: loc };
    bindings.set(b.id, b);
    order.push(b.id);
    names.set(name, b.id);
    if (parent) parent.children.push(b.id);
    return b;
  }

  const namesLabel = (bs) => bs.map((b) => `「${b.name}」`).join('、');

  function locOf(node) {
    const raw = node.__leaf ?? (node.if ? `if ${node.if}` : node.text ?? '');
    let parsed = null;
    try { parsed = parseInstruction(node.__leaf ?? raw); } catch { /* reported by caller */ }
    const text = String(raw).trim().replace(/\s+/g, ' ');
    return { seq: node.__seq || 0, path: node.__path, depth: node.__depth || 0, text, op: parsed?.op ?? '' };
  }

  function execNodes(nodes) {
    for (const node of nodes) {
      if (node && typeof node === 'object' && typeof node.if === 'string') execIf(node);
      else execLeaf(node);
    }
  }

  function execIf(node) {
    let cond;
    try { cond = parseCondition(node.if); }
    catch (e) { record(locOf(node), 'if', false, 'DOC_PARSE', e.message, { cond: node.if }); return; }
    const value = evalExpr(cond.expr, vals);
    const taken = value ? 'then' : 'else';
    no += 1;
    steps.push({
      no, seq: 0, path: node.__path, text: `if ${node.if.trim().replace(/\s+/g, ' ')}`, op: 'if', depth: node.__depth || 0,
      ok: true, event: 'BRANCH', cond: node.if, condValue: value, taken,
      note: `开关条件 ${node.if} = ${value}，进入 ${taken} 分支`, state: snapshot(),
    });
    execNodes(value ? (node.then || []) : (node.else || []));
  }

  function execLeaf(node) {
    let inp;
    try { inp = parseInstruction(node.__leaf); }
    catch (e) { record(locOf(node), 'unknown', false, 'DOC_PARSE', e.message); return; }
    const loc = locOf(node);
    const [a0, a1, a2] = inp.args;

    if (inp.op === 'own') {
      if (get(a0)) return record(loc, 'own', false, 'NAME_ALREADY_BOUND', `名称「${a0}」已是活跃绑定，不能覆盖`);
      addBinding(a0, 'owner', null, loc);
      return record(loc, 'own', true, '', '', { event: 'OWNED', focusId: get(a0).id, note: `建立资源与同名所有者「${a0}」` });
    }

    if (inp.op === 'shared' || inp.op === 'mut') {
      const mode = inp.op;
      if (get(a2)) return record(loc, mode, false, 'NAME_ALREADY_BOUND', `新引用名「${a2}」与活跃绑定同名，不能覆盖`);
      const src = get(a0);
      if (!src) return record(loc, mode, false, 'NAME_NOT_BOUND', `源「${a0}」未建立或已结束`);
      if (src.kind === 'owner') {
        const roots = activeKids(src);
        if (mode === 'shared') {
          const mut = roots.find((r) => r.kind === 'mut');
          if (mut) return record(loc, mode, false, 'EXCLUSIVE_ROOT_CONFLICT_SHARED', `所有者「${a0}」已有活跃独占根借用「${mut.name}」`);
        } else if (roots.length > 0) {
          return record(loc, mode, false, 'EXCLUSIVE_ROOT_CONFLICT_OTHER', `资源「${a0}」已有活跃根借用 ${namesLabel(roots)}；独占引用排斥其他根借用`);
        }
      } else if (src.kind === 'shared' && mode === 'mut') {
        return record(loc, mode, false, 'MUT_FROM_SHARED', `不能从共享引用「${a0}」派生独占引用「${a2}」`);
      }
      const before = src.kind === 'mut' && !isFrozen(src) ? 'mut' : null;
      const child = addBinding(a2, mode, src, loc);
      const transitions = [];
      if (before === 'mut' && isFrozen(src)) transitions.push({ name: src.name, from: 'mut', to: 'frozen' });
      return record(loc, mode, true, '', '', {
        event: mode === 'mut' ? 'BORROW_MUT' : 'BORROW_SHARED', focusId: child.id, transitions,
        note: `从${src.kind === 'owner' ? '所有者' : src.kind === 'mut' ? '独占引用' : '共享引用'}「${a0}」取得${mode === 'mut' ? '独占' : '共享'}引用「${a2}」`
          + (src.kind === 'mut' ? `；父引用「${src.name}」暂时冻结` : ''),
      });
    }

    if (inp.op === 'read' || inp.op === 'write') {
      const acc = inp.op;
      const b = get(a0);
      if (!b) return record(loc, acc, false, 'NAME_NOT_BOUND', `名称「${a0}」未建立或已结束，引用不可用`);
      if (b.kind === 'shared' && acc === 'write') {
        return record(loc, acc, false, 'SHARED_READONLY', `共享引用「${a0}」只读，不能 write`);
      }
      if (b.kind === 'mut' && isFrozen(b)) {
        return record(loc, acc, false, 'FROZEN_BY_CHILD',
          `独占引用「${a0}」仍有活跃子引用 ${namesLabel(activeKids(b))}，父引用冻结，${acc} 禁止`);
      }
      if (b.kind === 'owner') {
        const roots = activeKids(b);
        if (acc === 'read') {
          const muts = roots.filter((r) => r.kind === 'mut');
          if (muts.length) return record(loc, acc, false, 'OWNER_READ_EXCLUSIVE_ROOT', `所有者「${a0}」有活跃独占根借用 ${namesLabel(muts)}`);
        } else if (roots.length) {
          return record(loc, acc, false, 'OWNER_WRITE_HAS_BORROWS', `所有者「${a0}」存在活跃借用 ${namesLabel(roots)}，write 要求无借用`);
        }
      }
      return record(loc, acc, true, '', '', { event: acc === 'write' ? 'ACCESS_WRITE' : 'ACCESS_READ', focusId: b.id });
    }

    if (inp.op === 'end') {
      const b = get(a0);
      if (!b) return record(loc, 'end', false, 'NAME_NOT_BOUND', `「${a0}」未建立或已结束，不能 end`);
      if (b.kind === 'owner') return record(loc, 'end', false, 'END_OWNER_NOT_REF', `end 只能结束引用，不能结束所有者「${a0}」`);
      const kids = activeKids(b);
      if (kids.length) return record(loc, 'end', false, 'END_HAS_ACTIVE_CHILDREN', `不能结束父引用「${a0}」：仍有活跃子引用 ${namesLabel(kids)}`);
      const parent = b.parentId ? bindings.get(b.parentId) : null;
      const parentWasFrozen = parent && parent.kind === 'mut' && isFrozen(parent);
      b.active = false; b.reason = 'ended'; names.delete(b.name);
      const transitions = [{ name: b.name, from: b.kind, to: 'ended' }];
      if (parentWasFrozen && parent && !isFrozen(parent)) transitions.push({ name: parent.name, from: 'frozen', to: 'mut' });
      return record(loc, 'end', true, '', '', { event: 'ENDED', focusId: b.id, transitions, note: `结束引用「${a0}」` + (transitions.length > 1 ? `；父独占引用「${parent.name}」恢复` : '') });
    }

    if (inp.op === 'move') {
      const src = get(a0);
      if (!src) return record(loc, 'move', false, 'NAME_NOT_BOUND', `移动源「${a0}」未建立或已结束`);
      if (src.kind !== 'owner') return record(loc, 'move', false, 'MOVE_SOURCE_NOT_OWNER', `move 源「${a0}」是引用，不是所有者`);
      if (get(a2)) return record(loc, 'move', false, 'MOVE_TARGET_BOUND', `移动目标名「${a2}」当前已绑定`);
      const roots = activeKids(src);
      if (roots.length) return record(loc, 'move', false, 'MOVE_HAS_BORROWS', `所有者「${a0}」存在活跃借用 ${namesLabel(roots)}，不能转移所有权`);
      src.active = false; src.reason = 'moved'; names.delete(src.name);
      const dst = addBinding(a2, 'owner', null, loc);
      return record(loc, 'move', true, '', '', { event: 'MOVED', focusId: dst.id, transitions: [{ name: a0, from: 'owner', to: 'moved' }] });
    }
  }

  execNodes(work.program ?? []);

  return {
    assignment: vals,
    flags,
    steps,
    diagnostics,
    ok: diagnostics.length === 0,
    finalState: snapshot(),
  };
}

// Independent minimal-witness search: enumerate assignments in the spec order
// with the standalone replayer and return the first one reproducing the target
// location/code. Used by tests and the UI's witness verification.
export function findMinimalWitness(doc, locPath, code) {
  const work = JSON.parse(JSON.stringify(doc));
  assignLocations(work);
  const flags = effectiveFlags(work);
  for (const assignment of enumerateAssignments(flags)) {
    const result = replayDocument(doc, assignment);
    const hit = result.diagnostics.find((d) => d.path === locPath && (!code || d.code === code));
    if (hit) return { assignment, flags, hit, result };
  }
  return null;
}
