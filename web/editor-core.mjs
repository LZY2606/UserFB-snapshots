// editor-core.mjs — framework-free editor model helpers shared by the DOM app
// and by test/checks.mjs. No DOM access here so the editing rules and the
// witness-staleness contract can be exercised under Node.

import { parseCondition, parseInstruction } from './replay.mjs';

// The three required course examples, kept byte-faithful to
// materials/cases.json; plus the switch-correlation sample from
// materials/borrow-program.json.
export const EXAMPLES = {
  normal: {
    title: '正常共享',
    subtitle: '多个共享引用共存，所有者仍可只读',
    doc: {
      program: [
        'own A',
        'shared A as r',
        'shared A as s',
        'read r',
        'read A',
        'end r',
        'read s',
      ],
    },
  },
  counterexample: {
    title: '重借用冻结',
    subtitle: '独占引用派生子女后父引用冻结，子女结束才恢复',
    doc: {
      program: [
        'own A',
        'mut A as p',
        'mut p as c',
        'write p',
        'end c',
        'write p',
      ],
    },
  },
  recovery: {
    title: '相关分支',
    subtitle: '同一开关的两次判断保持关联，不拼出不可能的冲突',
    doc: {
      flags: ['b'],
      program: [
        'own A',
        'own B',
        {
          if: 'b',
          then: ['mut A as r'],
          else: ['mut B as r'],
        },
        {
          if: 'b',
          then: ['write B'],
          else: ['write A'],
        },
      ],
    },
  },
  'borrow-switch': {
    title: '材料示例 · 开关借用',
    subtitle: 'materials/borrow-program.json：两条开关路径都触发同一冻结',
    doc: {
      flags: ['b'],
      program: [
        'own A',
        'own B',
        { if: 'b', then: ['mut A as r'], else: ['mut B as r'] },
        'shared r as s',
        'write r',
        'end s',
        'write r',
        'end r',
      ],
    },
  },
};

export const OP_META = {
  own: { label: 'own 建立所有者', color: '#15803d' },
  shared: { label: 'shared 共享引用', color: '#1d4ed8' },
  mut: { label: 'mut 独占引用', color: '#b45309' },
  read: { label: 'read 读取', color: '#0f766e' },
  write: { label: 'write 写入', color: '#be123c' },
  end: { label: 'end 结束引用', color: '#475569' },
  move: { label: 'move 转移所有权', color: '#7c3aed' },
  if: { label: 'if 分支（只读开关）', color: '#6d28d9' },
};

export function blankDoc() {
  return { flags: [], program: [] };
}

export function cloneDoc(doc) {
  return JSON.parse(JSON.stringify(doc ?? blankDoc()));
}

export function normalizeDoc(doc) {
  const d = cloneDoc(doc);
  if (!Array.isArray(d.flags)) d.flags = [];
  if (!Array.isArray(d.program)) d.program = [];
  d.flags = d.flags.map((f) => String(f)).filter(Boolean);
  return d;
}

// Non-mutating location index: path -> { seq, text, op, depth }.
export function locationIndex(doc) {
  const map = new Map();
  let seq = 0;
  const walk = (nodes, prefix, depth) => {
    (nodes || []).forEach((node, i) => {
      const path = `${prefix}[${i}]`;
      if (typeof node === 'string') {
        seq += 1;
        let op = '';
        try { op = parseInstruction(node).op; } catch { op = ''; }
        map.set(path, { seq, path, text: node.trim().replace(/\s+/g, ' '), op, depth });
      } else if (node && typeof node === 'object' && typeof node.if === 'string') {
        map.set(path, { seq: 0, path, text: `if ${node.if}`, op: 'if', depth });
        walk(node.then, `${path}.then`, depth + 1);
        walk(node.else, `${path}.else`, depth + 1);
      }
    });
  };
  walk(doc?.program ?? [], 'program', 0);
  return map;
}

// Live editor validation; the Go checker remains the authoritative analyzer.
export function validateDoc(doc) {
  const errors = [];
  const flags = new Set(doc?.flags ?? []);
  if ((doc?.flags ?? []).length > 8) {
    errors.push({ path: 'flags', message: '最多 8 个 flag' });
  }
  for (const f of doc?.flags ?? []) {
    if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(f)) {
      errors.push({ path: 'flags', message: `flag 名「${f}」不合法` });
    }
  }
  let leafCount = 0;
  const walk = (nodes) => {
    for (const node of nodes || []) {
      if (typeof node === 'string') {
        leafCount += 1;
        try { parseInstruction(node); }
        catch (e) { errors.push({ path: '', message: e.message, text: node }); }
      } else if (node && typeof node === 'object') {
        try { parseCondition(node.if); }
        catch (e) { errors.push({ path: '', message: `条件：${e.message}`, text: `if ${node.if}` }); }
        walk(node.then);
        walk(node.else);
      }
    }
  };
  walk(doc?.program);
  if (leafCount > 150) errors.push({ path: 'program', message: `最多 150 条指令，当前 ${leafCount}` });
  // Conditions referencing flags not declared is allowed (analyzer auto-collects),
  // but unknown syntax is reported above.
  return { errors, leafCount, flags: [...flags] };
}

export function shortHash(h) {
  return h ? String(h).slice(0, 10) : '—';
}

// A saved witness is bound to the program hash returned by the analyzer.
export function witnessStatus(witness, currentHash) {
  if (!witness || !witness.programHash) return 'unbound';
  return witness.programHash === currentHash ? 'current' : 'stale';
}

export function assignmentText(assignment, flags) {
  const fs = flags && flags.length ? flags : Object.keys(assignment ?? {}).sort();
  return fs.map((f) => `${f}=${assignment?.[f] ? 'true' : 'false'}`).join('  ');
}

export const SYNTAX_HELP = `
指令（每行一条，名称为字母/下划线开头的标识符）：
  own A                 建立独立资源与同名所有者 A
  shared A as r         从所有者或引用取得共享引用 r（只读，可共存）
  mut A as p            取得独占引用 p（排斥其他根借用）
  shared p as c         从重借用：从独占引用派生子女会冻结父引用
  read r / write r      访问；共享引用只读，被冻结的独占引用禁访问
  end r                 结束引用（父引用须无活跃子引用）
  move A as B           转移所有权（源须为所有者、目标名未绑定、无借用）
分支：{ "if": "b", "then": [...], "else": [...] }
条件仅支持 flag 与 not / and / or / 括号，例如 (a and not b) or c；最多 8 个 flag、150 条指令。
if 不建立词法作用域：选中分支里建立的绑定在分支之后仍可用。
`.trim();
