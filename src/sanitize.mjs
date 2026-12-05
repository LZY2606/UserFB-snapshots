// 受限 HTML 清洗：白名单标签/属性；不引入任何脚本、样式、外链。
// 图片只允许 cid: 引用；纯 ES module，浏览器与 Node 测试共用（不依赖 DOM）。

const ALLOWED_TAGS = new Set([
  'p', 'br', 'b', 'i', 'u', 'strong', 'em', 'ul', 'ol', 'li',
  'h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'a', 'img', 'blockquote',
  'div', 'span', 'code', 'pre', 'hr', 'table', 'thead', 'tbody', 'tr', 'td', 'th',
]);
const VOID_TAGS = new Set(['br', 'img', 'hr']);
const ALLOWED_ATTRS = {
  a: new Set(['href', 'title']),
  img: new Set(['src', 'alt', 'title', 'width', 'height']),
  '*': new Set([]),
};
const ALLOWED_HREF = /^(https?:|mailto:|tel:)/i;
const CID_RE = /^cid:[A-Za-z0-9][A-Za-z0-9._-]*$/i;

function escapeText(s) {
  return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}
function escapeAttr(s) {
  return escapeText(s).replace(/"/g, '&quot;');
}

// 极简状态机分词：开始标签、结束标签、文本、注释/doctype（丢弃）。
function tokenize(html) {
  const tokens = [];
  let i = 0;
  while (i < html.length) {
    if (html[i] === '<') {
      if (html[i + 1] === '!' || html[i + 1] === '?') {
        const close = html.indexOf('>', i);
        i = close < 0 ? html.length : close + 1;
        continue; // 注释、DOCTYPE、处理指令一律丢弃
      }
      const close = html.indexOf('>', i);
      if (close < 0) {
        tokens.push({ type: 'text', value: html.slice(i) });
        break;
      }
      const raw = html.slice(i + 1, close);
      i = close + 1;
      if (raw.startsWith('/')) {
        tokens.push({ type: 'close', name: raw.slice(1).trim().toLowerCase() });
      } else {
        const selfClose = raw.endsWith('/');
        const inner = selfClose ? raw.slice(0, -1) : raw;
        const sp = inner.match(/^([a-zA-Z][a-zA-Z0-9]*)/);
        if (!sp) continue;
        const name = sp[1].toLowerCase();
        // script/style 为 raw-text 元素：整体吞掉到对应闭合标签，内部的 < 不分词。
        if (name === 'script' || name === 'style') {
          const closeRe = new RegExp(`</${name}\\s*>`, 'i');
          const rest = html.slice(i);
          const m = rest.match(closeRe);
          i = m ? i + m.index + m[0].length : html.length;
          continue;
        }
        const attrs = [];
        const attrRe = /([a-zA-Z_:][-a-zA-Z0-9_:.]*)\s*(?:=\s*("([^"]*)"|'([^']*)'|([^\s]+)))?/g;
        let m;
        const attrRest = inner.slice(sp[0].length);
        while ((m = attrRe.exec(attrRest)) !== null) {
          attrs.push([m[1].toLowerCase(), m[3] ?? m[4] ?? m[5] ?? '']);
        }
        tokens.push({ type: 'open', name, attrs, selfClose: selfClose || VOID_TAGS.has(name) });
      }
    } else {
      const next = html.indexOf('<', i);
      const end = next < 0 ? html.length : next;
      tokens.push({ type: 'text', value: html.slice(i, end) });
      i = end;
    }
  }
  return tokens;
}

// 输出安全 HTML。未闭合标签自动补全；不允许的标签整体移除（其子内容仍按文本/子标签规则处理）。
export function sanitizeHtml(input) {
  const tokens = tokenize(String(input ?? ''));
  const out = [];
  const stack = [];
  const dropDepth = { n: 0 };

  const allowedAttr = (tag, attr) =>
    (ALLOWED_ATTRS[tag] && ALLOWED_ATTRS[tag].has(attr)) ||
    (ALLOWED_ATTRS['*'] && ALLOWED_ATTRS['*'].has(attr));

  for (const tok of tokens) {
    if (tok.type === 'text') {
      if (dropDepth.n === 0) out.push(escapeText(tok.value));
      continue;
    }
    if (tok.type === 'close') {
      if (dropDepth.n > 0) { dropDepth.n--; continue; }
      const idx = stack.lastIndexOf(tok.name);
      if (idx >= 0) {
        while (stack.length > idx) out.push(`</${stack.pop()}>`);
      }
      continue;
    }
    // open
    if (!ALLOWED_TAGS.has(tok.name)) {
      if (!tok.selfClose) dropDepth.n++; // 非白名单元素的内容整体丢弃
      continue;
    }
    if (dropDepth.n > 0) {
      if (!tok.selfClose) dropDepth.n++;
      continue;
    }
    const safeAttrs = [];
    for (const [k, v] of tok.attrs) {
      if (!allowedAttr(tok.name, k)) continue;
      if (tok.name === 'img' && k === 'src') {
        if (!CID_RE.test(v.trim())) continue; // 只接受 cid: 内联引用
        safeAttrs.push(`src="${escapeAttr(v.trim())}"`);
      } else if (tok.name === 'a' && k === 'href') {
        if (!ALLOWED_HREF.test(v.trim())) continue;
        safeAttrs.push(`href="${escapeAttr(v.trim())}"`);
      } else {
        safeAttrs.push(`${k}="${escapeAttr(v)}"`);
      }
    }
    if (tok.name === 'img' && !safeAttrs.some((a) => a.startsWith('src='))) continue;
    out.push(`<${tok.name}${safeAttrs.length ? ' ' + safeAttrs.join(' ') : ''}${tok.selfClose ? ' /' : ''}>`);
    if (!tok.selfClose) stack.push(tok.name);
  }
  while (stack.length) out.push(`</${stack.pop()}>`);
  return out.join('');
}

// 纯文本版：去标签 + 实体反转义，供没有 HTML 能力的客户端使用。
export function htmlToText(html) {
  return sanitizeHtml(String(html ?? ''))
    .replace(/<\s*br\s*\/?>/gi, '\n')
    .replace(/<\/(p|div|li|h[1-6]|tr|blockquote|pre)>/gi, '\n')
    .replace(/<li[^>]*>/gi, '- ')
    .replace(/<[^>]+>/g, '')
    .replace(/&quot;/g, '"').replace(/&lt;/g, '<').replace(/&gt;/g, '>')
    .replace(/&amp;/g, '&')
    .replace(/\n{3,}/g, '\n\n')
    .trim();
}
