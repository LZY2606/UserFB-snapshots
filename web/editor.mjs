// editor.mjs — native browser-side DSL editing support for the borrow-graph
// language. It parses the line/block DSL into the exact canonical JSON AST
// shape consumed by the Go service (string instructions and
// {"if": expr, "then": [...], "else": [...]} nodes). It has no DOM dependency
// so test/checks.mjs can assert on it directly in Node.

export const OP_LABELS = {
  own: '建立所有者',
  shared: '取得共享引用',
  mut: '取得独占引用',
  read: '只读访问',
  write: '写入访问',
  end: '结束引用',
  move: '转移所有权',
};

export const CODE_LABELS = {
  NAME_TAKEN: '名称重复绑定',
  SOURCE_MISSING: '源尚未建立',
  SOURCE_ENDED: '源引用已结束',
  SHARED_CONFLICTS_EXCLUSIVE: '共享与独占根借用冲突',
  EXCLUSIVE_CONFLICTS_BORROWS: '独占根借用排斥其他借用',
  OWNER_READ_EXCLUSIVE_ROOT: '所有者读遇到独占根借用',
  OWNER_WRITE_HAS_BORROWS: '所有者写时仍有借用',
  SHARED_REFERENCE_READONLY: '共享引用只读',
  EXCLUSIVE_FROZEN_BY_CHILD: '独占引用被子引用冻结',
  END_TARGET_UNAVAILABLE: '结束目标不可用',
  END_TARGET_IS_OWNER: '不能结束所有者',
  END_HAS_ACTIVE_CHILDREN: '仍有活跃子引用',
  MOVE_SOURCE_NOT_OWNER: '移动源不是所有者',
  MOVE_TARGET_ALREADY_BOUND: '移动目标名已绑定',
  MOVE_WITH_ACTIVE_BORROWS: '有借用时不能转移所有权',
};

const NAME_RE = /^[A-Za-z_][A-Za-z0-9_]*$/;
const EXPR_TOKEN_RE = /[A-Za-z_][A-Za-z0-9_]*|[()]/g;
const KEYWORDS = new Set(['and', 'or', 'not', 'if', 'else', 'end', 'then', 'own', 'shared', 'mut', 'read', 'write', 'end', 'move', 'as', 'to']);

function tokenizeExpr(text) {
  return text.match(EXPR_TOKEN_RE) || [];
}

// Tiny recursive-descent validator for if conditions; returns collected flags.
function parseCondition(text, lineNo, errors) {
  const toks = tokenizeExpr(text);
  let pos = 0;
  const ids = [];
  const cur = () => toks[pos] ?? '';
  const adv = () => toks[pos++] ?? '';

  function parseOr() {
    let left = parseAnd();
    while (cur() === 'or') { adv(); const right = parseAnd(); left = { or: [left, right] }; }
    return left;
  }
  function parseAnd() {
    let left = parseNot();
    while (cur() === 'and') { adv(); const right = parseNot(); left = { and: [left, right] }; }
    return left;
  }
  function parseNot() {
    if (cur() === 'not') { adv(); return { not: parseNot() }; }
    return parseAtom();
  }
  function parseAtom() {
    const t = adv();
    if (t === '') { errors.push({ line: lineNo, message: 'if 条件不完整' }); return { id: '' }; }
    if (t === '(') {
      const e = parseOr();
      if (adv() !== ')') errors.push({ line: lineNo, message: '条件缺少右括号 )' });
      return e;
    }
    if (t === ')') { errors.push({ line: lineNo, message: '条件有多余的右括号 )' }); return { id: t }; }
    if (KEYWORDS.has(t)) { errors.push({ line: lineNo, message: `条件中意外的保留字 “${t}”` }); return { id: t }; }
    if (!NAME_RE.test(t)) { errors.push({ line: lineNo, message: `条件中非法标识符 “${t}”` }); return { id: t }; }
    ids.push(t);
    return { id: t };
  }

  if (toks.length === 0) errors.push({ line: lineNo, message: 'if 后缺少布尔条件' });
  parseOr();
  if (pos !== toks.length) errors.push({ line: lineNo, message: `条件在 “${toks[pos]}” 附近无法解析` });
  return ids;
}

function validateInstruction(tokens, lineNo, errors) {
  const op = tokens[0];
  const name = (t, what) => {
    if (!NAME_RE.test(t ?? '')) errors.push({ line: lineNo, message: `${what}名称 “${t ?? ''}” 非法（需字母/下划线开头）` });
  };
  switch (op) {
    case 'own':
      if (tokens.length !== 2) errors.push({ line: lineNo, message: 'own 语法：own <所有者名>' });
      else name(tokens[1], '所有者');
      break;
    case 'read':
    case 'write':
    case 'end':
      if (tokens.length !== 2) errors.push({ line: lineNo, message: `${op} 语法：${op} <名称>` });
      else name(tokens[1], '名称');
      break;
    case 'shared':
    case 'mut':
      if (tokens.length !== 4 || tokens[2] !== 'as') {
        errors.push({ line: lineNo, message: `${op} 语法：${op} <源名称> as <新引用名>` });
      } else { name(tokens[1], '源'); name(tokens[3], '新引用'); }
      break;
    case 'move':
      if (tokens.length !== 4 || (tokens[2] !== 'as' && tokens[2] !== 'to')) {
        errors.push({ line: lineNo, message: 'move 语法：move <源所有者名> as <目标名>' });
      } else { name(tokens[1], '源所有者'); name(tokens[3], '目标'); }
      break;
    default:
      errors.push({ line: lineNo, message: `未知指令 “${op}”（支持 own/shared/mut/read/write/end/move/if/else/end）` });
  }
}

/**
 * Parse the line DSL into the material JSON AST.
 * @returns {{ok:true, flags:string[], program:any[]} | {ok:false, errors:{line:number,message:string}[]}}
 */
export function parseDSL(source) {
  const errors = [];
  const program = [];
  const flagSet = new Set();
  const stack = [{ arr: program, kind: 'root', line: 0 }];

  const currentArray = () => {
    const top = stack[stack.length - 1];
    if (top.kind === 'if') return top.branch === 'then' ? top.node.then : top.node.else;
    return top.arr;
  };

  const lines = String(source).split(/\r?\n/);
  lines.forEach((rawLine, idx) => {
    const lineNo = idx + 1;
    let line = rawLine.replace(/(^|\s)(#|\/\/).*$/, '$1').trim();
    if (!line) return;
    const tokens = line.split(/\s+/);
    const kw = tokens[0];

    if (kw === 'if') {
      const exprText = tokens.slice(1).join(' ');
      const ids = parseCondition(exprText, lineNo, errors);
      ids.forEach((f) => flagSet.add(f));
      const node = { if: exprText, then: [], else: [] };
      currentArray().push(node);
      stack.push({ kind: 'if', node, branch: 'then', line: lineNo });
      return;
    }
    if (kw === 'else') {
      const top = stack[stack.length - 1];
      if (!top || top.kind !== 'if' || top.branch !== 'then') {
        errors.push({ line: lineNo, message: 'else 没有匹配的 if（或 else 重复）' });
        return;
      }
      if (tokens.length !== 1) errors.push({ line: lineNo, message: 'else 后不应有内容' });
      top.branch = 'else';
      return;
    }
    if (kw === 'end' && tokens.length === 1) {
      const top = stack[stack.length - 1];
      if (!top || top.kind !== 'if') {
        errors.push({ line: lineNo, message: 'end 没有匹配的 if' });
        return;
      }
      stack.pop();
      return;
    }

    validateInstruction(tokens, lineNo, errors);
    currentArray().push(tokens.join(' '));
  });

  for (let i = stack.length - 1; i >= 1; i--) {
    if (stack[i].kind === 'if') {
      errors.push({ line: stack[i].line, message: `if 块缺少 end（该 if 开始于第 ${stack[i].line} 行）` });
    }
  }

  const flags = [...flagSet].sort();
  if (flags.length > 8) errors.push({ line: 1, message: `最多 8 个只读布尔 flag，当前条件中出现了 ${flags.length} 个：${flags.join(', ')}` });

  if (errors.length) return { ok: false, errors };
  return { ok: true, flags, program };
}

/** Re-indent DSL according to if/else/end block structure. */
export function formatDSL(source) {
  const out = [];
  let indent = 0;
  for (const rawLine of String(source).split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line) { out.push(''); continue; }
    const kw = line.split(/\s+/)[0];
    const isBlockEnd = kw === 'end' && line.split(/\s+/).length === 1;
    if (isBlockEnd) indent = Math.max(0, indent - 1);
    const pad = kw === 'else' ? '  '.repeat(Math.max(0, indent - 1)) : '  '.repeat(indent);
    out.push(pad + line);
    if (kw === 'if') indent += 1;
  }
  return out.join('\n');
}

/** Lex-order assignment: flags sorted by id, false < true, first flag MSB. */
export function assignmentAtRank(flags, rank) {
  const fs = flags || [];
  const m = {};
  const n = fs.length;
  fs.forEach((f, i) => { m[f] = ((rank >> (n - 1 - i)) & 1) === 1; });
  return m;
}

export function rankOfAssignment(flags, assignment) {
  let rank = 0;
  const fs = flags || [];
  const n = fs.length;
  fs.forEach((f, i) => { if (assignment?.[f]) rank |= 1 << (n - 1 - i); });
  return rank;
}

export function shortHash(h) {
  return h ? h.slice(0, 10) : '—';
}
