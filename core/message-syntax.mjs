/**
 * Offline parser, formatter and rename planner for the restricted message
 * syntax used by the product-copy team.
 *
 * Grammar
 *   message   := (text | quoted | placeholder)*
 *   quoted    := "'" (char | "''")* "'"          // literal, opaque to syntax
 *   placeholder := "{" ws name ws "}"
 *                | "{" ws name ws "," ws "plural" ws "," pluralBody "}"
 *   pluralBody := (ws selector ws "{" message "}")+ ws "}"
 *   selector  := "=" digits | "zero" | "one" | "two" | "few" | "many" | "other"
 *
 * Two adjacent single quotes stand for one literal quote character. A quoted
 * literal may be nested inside a plural branch and may contain braces; those
 * braces are never syntax.
 *
 * Everything here is plain JavaScript with no dependencies, so the same module
 * runs in the browser and on the Node.js server.
 */

export const PLURAL_CATEGORIES = Object.freeze([
  'zero',
  'one',
  'two',
  'few',
  'many',
  'other',
]);

const CATEGORY_SET = new Set(PLURAL_CATEGORIES);
const IDENTIFIER_RE = /^[A-Za-z_][A-Za-z0-9_]*$/;
const IDENT_START_RE = /[A-Za-z_]/;
const IDENT_PART_RE = /[A-Za-z0-9_]/;
const DIGIT_RE = /[0-9]/;

export function isValidIdentifier(name) {
  return typeof name === 'string' && IDENTIFIER_RE.test(name);
}

function ws(ch) {
  return ch === ' ' || ch === '\t' || ch === '\n' || ch === '\r';
}

function positionAt(source, offset) {
  const clamped = Math.max(0, Math.min(source.length, offset));
  let line = 1;
  let lineStart = 0;
  for (let i = 0; i < clamped; i += 1) {
    if (source[i] === '\n') {
      line += 1;
      lineStart = i + 1;
    }
  }
  return {line, column: clamped - lineStart + 1};
}

function range(source, start, end) {
  const from = positionAt(source, start);
  const to = positionAt(source, end);
  return {
    start,
    end,
    line: from.line,
    column: from.column,
    endLine: to.line,
    endColumn: to.column,
  };
}

function context(source, start, end, radius = 14) {
  const left = Math.max(0, start - radius);
  const right = Math.min(source.length, end + radius);
  return `${left > 0 ? '…' : ''}${source.slice(left, right)}${right < source.length ? '…' : ''}`;
}

class Parser {
  constructor(source, locale = null) {
    this.source = source;
    this.locale = locale;
    this.i = 0;
    this.errors = [];
    this.references = [];
    this.literals = [];
  }

  error(code, message, start, end = start + 1) {
    const safeStart = Math.max(0, Math.min(this.source.length, start));
    const safeEnd = Math.max(safeStart, Math.min(this.source.length, end));
    this.errors.push({
      code,
      message,
      ...range(this.source, safeStart, safeEnd),
      context: context(this.source, safeStart, safeEnd),
    });
  }

  reference(name, kind, nameStart, nameEnd, path) {
    this.references.push({
      name,
      kind,
      path,
      ...range(this.source, nameStart, nameEnd),
      context: context(this.source, nameStart, nameEnd),
    });
  }

  skipWhitespace() {
    while (this.i < this.source.length && ws(this.source[this.i])) this.i += 1;
  }

  readIdentifier() {
    const start = this.i;
    if (!IDENT_START_RE.test(this.source[this.i] || '')) return null;
    this.i += 1;
    while (this.i < this.source.length && IDENT_PART_RE.test(this.source[this.i])) this.i += 1;
    return {name: this.source.slice(start, this.i), start, end: this.i};
  }

  /** Scan a quoted literal. Leaves this.i just after the closing quote. */
  readQuotedLiteral() {
    const start = this.i;
    this.i += 1;
    let value = '';
    let closed = false;
    while (this.i < this.source.length) {
      const ch = this.source[this.i];
      if (ch === "'") {
        if (this.source[this.i + 1] === "'") {
          value += "'";
          this.i += 2;
          continue;
        }
        this.i += 1;
        closed = true;
        break;
      }
      value += ch;
      this.i += 1;
    }
    if (!closed) {
      this.error(
        'unterminated-literal',
        "单引号字面量未闭合；如只想输出一个单引号，请写成两个相邻单引号 ''",
        start,
        this.source.length,
      );
    }
    const literal = {
      type: 'literal',
      value,
      closed,
      ...range(this.source, start, this.i),
    };
    this.literals.push({
      value,
      closed,
      ...range(this.source, start, this.i),
      context: context(this.source, start, this.i),
    });
    return literal;
  }

  /**
   * Skip to the closing brace matching an already-consumed opening brace.
   * Quoted literals are skipped so braces inside them do not affect depth.
   */
  skipElement() {
    let depth = 1;
    while (this.i < this.source.length && depth > 0) {
      const ch = this.source[this.i];
      if (ch === "'") {
        // Skip a quoted literal, including doubled quotes.
        this.i += 1;
        while (this.i < this.source.length) {
          if (this.source[this.i] === "'") {
            if (this.source[this.i + 1] === "'") {
              this.i += 2;
              continue;
            }
            this.i += 1;
            break;
          }
          this.i += 1;
        }
        continue;
      }
      if (ch === '{') depth += 1;
      if (ch === '}') depth -= 1;
      this.i += 1;
    }
    return this.i;
  }

  /** Parse text/literals/placeholders until EOF or an unmatched `}`. */
  parseSequence(stopAtBrace, path) {
    const start = this.i;
    const children = [];
    let text = '';
    let textStart = this.i;

    const flush = () => {
      if (textStart < this.i) {
        children.push({
          type: 'text',
          value: text,
          ...range(this.source, textStart, this.i),
        });
      }
      text = '';
      textStart = this.i;
    };

    while (this.i < this.source.length) {
      const ch = this.source[this.i];

      if (ch === '}' && stopAtBrace) break;

      if (ch === '}') {
        flush();
        this.error('unexpected-closing-brace', '多余的右花括号 }', this.i, this.i + 1);
        this.i += 1;
        textStart = this.i;
        continue;
      }

      if (ch === "'") {
        if (this.source[this.i + 1] === "'") {
          // Outside a literal: two adjacent quotes represent one quote char.
          text += "'";
          this.i += 2;
          continue;
        }
        flush();
        children.push(this.readQuotedLiteral());
        textStart = this.i;
        continue;
      }

      if (ch === '{') {
        flush();
        children.push(this.parsePlaceholder(path));
        textStart = this.i;
        continue;
      }

      if (ch === '\r' && this.source[this.i + 1] === '\n') {
        // Normalise CRLF so previews are stable across platforms.
        text += '\n';
        this.i += 2;
        continue;
      }

      text += ch;
      this.i += 1;
    }

    flush();
    return {type: 'message', start, end: this.i, children};
  }

  parsePlaceholder(path) {
    const start = this.i;
    this.i += 1;
    this.skipWhitespace();

    const nameToken = this.readIdentifier();
    if (!nameToken) {
      this.error('expected-name', '占位符里需要一个变量名', this.i, this.i + 1);
      this.skipElement();
      return {type: 'invalid', start, end: this.i};
    }

    this.skipWhitespace();
    if (this.i >= this.source.length) {
      this.error('unterminated-placeholder', '占位符缺少右花括号 }', start, this.source.length);
      return {type: 'invalid', start, end: this.i};
    }

    if (this.source[this.i] === '}') {
      this.i += 1;
      const node = {
        type: 'argument',
        name: nameToken.name,
        nameStart: nameToken.start,
        nameEnd: nameToken.end,
        ...range(this.source, start, this.i),
      };
      this.reference(nameToken.name, 'argument', nameToken.start, nameToken.end, path);
      return node;
    }

    if (this.source[this.i] !== ',') {
      this.error(
        'expected-comma-or-brace',
        '变量名后需要 `}` 或 `, plural, ...`',
        this.i,
        this.i + 1,
      );
      this.skipElement();
      return {type: 'invalid', start, end: this.i};
    }

    this.i += 1;
    this.skipWhitespace();
    const keyword = this.readIdentifier();
    if (!keyword || keyword.name !== 'plural') {
      this.error(
        'unsupported-placeholder',
        '只支持 {name} 和 {name, plural, ...} 两种占位符',
        keyword ? keyword.start : this.i,
        keyword ? keyword.end : this.i + 1,
      );
      this.skipElement();
      return {type: 'invalid', start, end: this.i};
    }

    this.skipWhitespace();
    if (this.i >= this.source.length || this.source[this.i] !== ',') {
      this.error('expected-comma', 'plural 关键字后需要逗号 ,', this.i, this.i + 1);
      this.skipElement();
      return {type: 'invalid', start, end: this.i};
    }
    this.i += 1;

    this.reference(nameToken.name, 'plural', nameToken.start, nameToken.end, path);

    const plural = {
      type: 'plural',
      name: nameToken.name,
      nameStart: nameToken.start,
      nameEnd: nameToken.end,
      branches: [],
      closed: false,
      start,
      end: start,
    };

    const seen = new Set();
    let hasOther = false;
    let branchCount = 0;

    while (this.i < this.source.length) {
      this.skipWhitespace();
      if (this.i >= this.source.length) break;

      if (this.source[this.i] === '}') {
        this.i += 1;
        plural.closed = true;
        plural.end = this.i;
        break;
      }

      const selectorStart = this.i;
      let selector = null;

      if (this.source[this.i] === '=') {
        this.i += 1;
        const digitStart = this.i;
        while (this.i < this.source.length && DIGIT_RE.test(this.source[this.i])) this.i += 1;
        if (this.i === digitStart) {
          this.error(
            'expected-plural-number',
            '`=` 后需要整数，例如 =0',
            selectorStart,
            this.i + 1,
          );
          selector = {
            kind: 'exact',
            raw: '=',
            value: null,
            key: 'exact:?',
            ...range(this.source, selectorStart, this.i),
          };
        } else {
          const digits = this.source.slice(digitStart, this.i);
          selector = {
            kind: 'exact',
            raw: `=${digits}`,
            value: Number(digits),
            // Numeric keys make =0 and =00 the same branch.
            key: `exact:${Number(digits)}`,
            ...range(this.source, selectorStart, this.i),
          };
        }
      } else {
        const token = this.readIdentifier();
        if (!token) {
          this.error(
            'expected-selector',
            '这里需要复数分类（one、other 等）或精确值（=0）',
            this.i,
            this.i + 1,
          );
          // Do not spin forever on garbage: consume one character and retry.
          this.i = Math.min(this.source.length, this.i + 1);
          continue;
        }
        selector = {
          kind: 'category',
          raw: token.name,
          name: token.name,
          key: `category:${token.name}`,
          ...range(this.source, token.start, token.end),
        };
        if (!CATEGORY_SET.has(token.name)) {
          this.error(
            'unknown-category',
            `未知的复数分类 ${token.name}；可用 ${PLURAL_CATEGORIES.join('/')} 或 =N`,
            token.start,
            token.end,
          );
        }
        if (token.name === 'other') hasOther = true;
      }

      if (seen.has(selector.key)) {
        this.error('duplicate-selector', `复数分类 ${selector.raw} 重复`, selector.start, selector.end);
      }
      seen.add(selector.key);

      this.skipWhitespace();
      if (this.i >= this.source.length || this.source[this.i] !== '{') {
        this.error(
          'expected-branch',
          '复数分类后需要紧跟一个 {分支内容}',
          this.i,
          this.i + 1,
        );
        this.skipElement();
        plural.end = this.i;
        break;
      }

      this.i += 1;
      const branchPath = path ? `${path}.${selector.raw}` : selector.raw;
      const body = this.parseSequence(true, branchPath);
      let branchEnd = this.i;
      if (this.i < this.source.length && this.source[this.i] === '}') {
        this.i += 1;
        branchEnd = this.i;
      } else {
        this.error(
          'unterminated-branch',
          '复数分支缺少右花括号 }',
          body.start,
          this.source.length,
        );
        branchEnd = this.i;
      }
      plural.branches.push({
        selector,
        body,
        index: branchCount,
        start: selector.start,
        end: branchEnd,
      });
      branchCount += 1;
    }

    plural.end = this.i;
    if (!plural.closed) {
      this.error('unterminated-plural', 'plural 缺少右花括号 }', start, this.source.length);
    }
    if (plural.branches.length === 0) {
      this.error('empty-plural', 'plural 至少需要一个分支', start, Math.max(plural.end, start + 1));
    }
    if (!hasOther) {
      this.error(
        'missing-other',
        'plural 必须包含 other 分支（各语言可有不同分类，但 other 必需）',
        start,
        Math.max(plural.end, start + 1),
      );
    }

    return plural;
  }
}

export function parseMessage(source, options = {}) {
  if (typeof source !== 'string') throw new TypeError('message source must be a string');
  const parser = new Parser(source, options.locale || null);
  const ast = parser.parseSequence(false, '');
  parser.errors.sort((a, b) => a.start - b.start || a.end - b.end);
  parser.references.sort((a, b) => a.start - b.start || a.end - b.end);
  parser.literals.sort((a, b) => a.start - b.start);
  return {
    source,
    locale: options.locale || null,
    ast,
    errors: parser.errors,
    references: parser.references,
    literals: parser.literals,
    variables: [...new Set(parser.references.map((r) => r.name))].sort(),
    valid: parser.errors.length === 0,
  };
}

/** Short, JSON-safe description used on the wire. */
export function describeParsed(parsed) {
  return {
    valid: parsed.valid,
    variables: parsed.variables,
    errors: parsed.errors.map((e) => ({
      code: e.code,
      message: e.message,
      start: e.start,
      end: e.end,
      line: e.line,
      column: e.column,
      endLine: e.endLine,
      endColumn: e.endColumn,
      context: e.context,
    })),
    references: parsed.references.map((r) => ({
      name: r.name,
      kind: r.kind,
      path: r.path,
      start: r.start,
      end: r.end,
      line: r.line,
      column: r.column,
      endLine: r.endLine,
      endColumn: r.endColumn,
      context: r.context,
    })),
    literals: parsed.literals.map((l) => ({
      value: l.value,
      start: l.start,
      end: l.end,
      line: l.line,
      column: l.column,
      endLine: l.endLine,
      endColumn: l.endColumn,
      context: l.context,
      closed: l.closed,
    })),
  };
}

export function applyEdits(source, edits) {
  // Apply right-to-left so earlier offsets stay valid.
  const ordered = [...edits].sort((a, b) => b.start - a.start || b.end - a.end);
  let result = source;
  for (const edit of ordered) {
    result = result.slice(0, edit.start) + edit.text + result.slice(edit.end);
  }
  return result;
}

/**
 * Plan a rename. Only name tokens that the parser recognised as syntax
 * references are edited. Text and quoted literals are never touched.
 *
 * Rejects (without producing edits):
 *   - invalid source syntax
 *   - `from` not present
 *   - `to` already a distinct parameter (would merge two bindings)
 *   - invalid resulting syntax
 */
export function planRename(parsed, from, to) {
  if (!parsed.valid) {
    return {
      ok: false,
      reason: 'invalid-syntax',
      message: '当前文本语法无效，不能重命名',
      errors: parsed.errors,
      affected: [],
      edits: [],
    };
  }
  if (!isValidIdentifier(from)) {
    return {
      ok: false,
      reason: 'invalid-source-name',
      message: `变量名 ${JSON.stringify(from)} 不符合语法`,
      affected: [],
      edits: [],
    };
  }
  if (!isValidIdentifier(to)) {
    return {
      ok: false,
      reason: 'invalid-target-name',
      message: `新变量名 ${JSON.stringify(to)} 不符合语法（只允许 A-Z a-z _ 与数字）`,
      affected: [],
      edits: [],
    };
  }
  if (from === to) {
    return {
      ok: false,
      reason: 'no-op',
      message: '新变量名与原变量名相同',
      affected: [],
      edits: [],
    };
  }

  const affected = parsed.references.filter((r) => r.name === from);
  if (affected.length === 0) {
    return {
      ok: false,
      reason: 'missing-source',
      message: `当前文本没有变量 ${from}`,
      affected: [],
      edits: [],
    };
  }

  const targetReferences = parsed.references.filter((r) => r.name === to);
  if (targetReferences.length > 0) {
    return {
      ok: false,
      reason: 'merge',
      message: `重命名会把两个原本独立的参数 ${from} 和 ${to} 合并成一个绑定`,
      affected,
      targetReferences,
      edits: [],
    };
  }

  const edits = affected.map((ref) => ({start: ref.start, end: ref.end, text: to}));
  const text = applyEdits(parsed.source, edits);
  const reparsed = parseMessage(text, {locale: parsed.locale});
  if (!reparsed.valid) {
    return {
      ok: false,
      reason: 'invalid-result',
      message: '重命名后语法将无效',
      errors: reparsed.errors,
      affected,
      edits: [],
    };
  }
  return {ok: true, from, to, affected, edits, text, parsed: reparsed};
}

/* ------------------------------------------------------------------ preview */

function selectBranch(plural, count, locale) {
  if (typeof count === 'number' && Number.isFinite(count)) {
    for (const branch of plural.branches) {
      if (
        branch.selector.kind === 'exact' &&
        branch.selector.value !== null &&
        branch.selector.value === count
      ) {
        return branch;
      }
    }
  }
  let category = 'other';
  if (Number.isFinite(count) && typeof Intl !== 'undefined' && Intl.PluralRules) {
    try {
      category = new Intl.PluralRules(locale || 'en').select(count);
    } catch {
      category = 'other';
    }
  }
  return (
    plural.branches.find(
      (b) => b.selector.kind === 'category' && b.selector.name === category,
    ) ||
    plural.branches.find((b) => b.selector.kind === 'category' && b.selector.name === 'other') ||
    plural.branches[plural.branches.length - 1] ||
    null
  );
}

function formatNode(node, values, locale) {
  if (!node) return '';
  switch (node.type) {
    case 'message':
      return node.children.map((child) => formatNode(child, values, locale)).join('');
    case 'text':
    case 'literal':
      return node.value;
    case 'argument': {
      const value = values?.[node.name];
      return value === undefined || value === null ? `{${node.name}}` : String(value);
    }
    case 'plural': {
      const raw = values?.[node.name];
      const count = raw === undefined || raw === null || raw === '' ? 1 : Number(raw);
      const branch = selectBranch(node, Number.isFinite(count) ? count : 1, locale);
      return branch ? formatNode(branch.body, values, locale) : '';
    }
    case 'invalid':
      return '';
    default:
      return '';
  }
}

/**
 * Render a message with sample values. Uses only built-in `Intl.PluralRules`.
 * Throws a SYNTAX_ERROR when the input is not valid; callers must show the
 * last valid version instead of rendering an invalid draft.
 */
export function formatMessage(input, values = {}, locale = 'en') {
  const parsed = typeof input === 'string' ? parseMessage(input, {locale}) : input;
  if (!parsed.valid) {
    const error = new Error('无法预览无效语法');
    error.code = 'SYNTAX_ERROR';
    error.errors = parsed.errors;
    throw error;
  }
  return formatNode(parsed.ast, values, locale);
}
